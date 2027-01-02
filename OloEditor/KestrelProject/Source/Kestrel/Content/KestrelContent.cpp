#include "OloEnginePCH.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Ledger/KestrelLedgerTypes.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include <format>
#include <limits>

namespace Kestrel::Content
{
    using namespace OloEngine;

    namespace
    {
        using F = ContentFieldSchema;

        // Default price ceiling in whole units. Recurring costs can need a lower one.
        constexpr i64 kMaxPrice = 1'000'000'000'000;

        ContentFieldSchema Price(std::string_view name, i64 maximum = kMaxPrice)
        {
            return F::Integer(name).Range(i64{ 0 }, maximum).ScaleIntegerBy(Ledger::kMinorUnitsPerWhole);
        }

        ContentTypeSchema Building()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kBuilding);
            schema.Version = 2;
            schema.IdPrefix = "kestrel.building.";
            schema.Fields.Add(F::String("Name").Presentation());
            // The build-mode tool order (key 1 is the lowest). Gameplay, not
            // presentation: keys reach only the first nine, so the order decides
            // which buildings can be placed.
            schema.Fields.Add(F::Integer("MenuOrder").Range(i64{ 1 }, i64{ 99 }));
            // Width (x), height (y), depth (z) in metres: the footprint and height
            // the placement checks use.
            schema.Fields.Add(F::Vec3("Size").Range(0.1, 500.0));
            schema.Fields.Add(Price("Cost"));
            // How many guests a restaurant or hut seats at once (#2318). The terrace counts in good weather only.
            schema.Fields.Add(F::Integer("SeatsInside").Range(i64{ 0 }, i64{ 10'000 }).Optional(ContentValue::MakeInteger(0)));
            schema.Fields.Add(F::Integer("SeatsTerrace").Range(i64{ 0 }, i64{ 10'000 }).Optional(ContentValue::MakeInteger(0)));
            // What extending it gives and costs (#2318): the seats inside it then has. 0: it cannot be extended.
            schema.Fields.Add(F::Integer("ExtendedSeatsInside").Range(i64{ 0 }, i64{ 10'000 }).Optional(ContentValue::MakeInteger(0)));
            schema.Fields.Add(F::Integer("ExtensionCost").Range(i64{ 0 }, i64{ 10'000'000 }).Optional(ContentValue::MakeInteger(0)));
            schema.Fields.Add(F::Vec4("Color").Range(0.0, 1.0).Presentation().Optional(ContentValue::MakeVec4(0.5, 0.5, 0.5, 1.0)));
            // Whether the build menu lists it. False for one that has no effect in the game yet; the commands still take it.
            schema.Fields.Add(F::Bool("Offered").Presentation().Optional(ContentValue::MakeBool(true)));
            // The building's model (#1930): its MeshSource asset handle in decimal, drawn
            // base-down and Size across (KestrelArtPipelineTest holds the model's spec to Size).
            // "0" (the default) is no model: the tinted build box, which is how a mod adds a
            // building before it has art. Presentation: the simulation never reads it.
            schema.Fields.Add(F::String("Mesh").Presentation().Optional(ContentValue::MakeString("0")));
            // The same building with snow on its roof, drawn while snow lies where it stands
            // (#2165). "0" (the default): it looks the same all year.
            schema.Fields.Add(F::String("SnowMesh").Presentation().Optional(ContentValue::MakeString("0")));
            // The same two models once it is extended.
            schema.Fields.Add(F::String("ExtendedMesh").Presentation().Optional(ContentValue::MakeString("0")));
            schema.Fields.Add(F::String("ExtendedSnowMesh").Presentation().Optional(ContentValue::MakeString("0")));
            schema.Fields.Add(F::ReferenceList("RequiresTech", kTechNode).Optional(ContentValue::MakeReferenceList()));
            return schema;
        }

        ContentTypeSchema LiftType()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kLiftType);
            // 3: the operated machine (#1743): spacing, rated capacity, loading by
            // skill and running cost. 4: the line's engineering (#1741): gradient,
            // spans, towers, rope clearance and sag, the carrier envelope a
            // crossing is checked against, and the price of a tower. 5: the level
            // pad under each station and the slope it takes (#2157). 6: the wind it takes (#1864).
            schema.Version = 6;
            schema.IdPrefix = "kestrel.lift.";
            schema.Fields.Add(F::String("Name").Presentation());
            schema.Fields.Add(F::Enum("Kind", { "Surface", "Aerial" }));
            // Passengers per carrier (a tow bar, a chair, a cabin).
            schema.Fields.Add(F::Integer("CarrierCapacity").Range(i64{ 1 }, i64{ 200 }));
            // Rope speed in metres per second.
            schema.Fields.Add(F::Number("RopeSpeed").Range(0.1, 15.0));
            // Metres of rope between two carriers (handles, bars, chairs).
            schema.Fields.Add(F::Number("CarrierSpacing").Range(1.0, 1000.0));
            // The catalogue's hourly capacity, which the machine must deliver to
            // within 5 % under a saturated queue (KestrelLifts.RatedCapacity*).
            schema.Fields.Add(F::Integer("RatedCapacity").Range(i64{ 1 }, i64{ 10'000 }));
            // The share of offered seats a rider of each skill takes, in percent
            // (G-07): the rest are missed while a beginner fumbles.
            schema.Fields.Add(F::Integer("BeginnerLoading").Range(i64{ 1 }, i64{ 100 }));
            schema.Fields.Add(F::Integer("IntermediateLoading").Range(i64{ 1 }, i64{ 100 }));
            schema.Fields.Add(F::Integer("ExpertLoading").Range(i64{ 1 }, i64{ 100 }));
            // Seconds a rider needs to get clear of the top station, added to the ride.
            schema.Fields.Add(F::Integer("UnloadSeconds").Range(i64{ 0 }, i64{ 120 }));
            // The drive's electrical power in kilowatts, shown with the lift.
            schema.Fields.Add(F::Number("PowerKilowatts").Range(0.1, 5000.0));
            // Running cost per operating hour, posted as Energy and Maintenance.
            constexpr i64 maxHourly = kMaxHourlyLiftCost / Ledger::kMinorUnitsPerWhole;
            schema.Fields.Add(Price("EnergyCostPerHour", maxHourly));
            schema.Fields.Add(Price("MaintenanceCostPerHour", maxHourly));
            // Gusts across the line, in km/h, from which it runs at WindSlowPercent of its speed and
            // from which it stops (#1864, Lifts/KestrelLiftWind.h).
            schema.Fields.Add(F::Integer("WindSlowKmh").Range(i64{ 1 }, i64{ 300 }));
            schema.Fields.Add(F::Integer("WindStopKmh").Range(i64{ 1 }, i64{ 300 }));
            schema.Fields.Add(F::Integer("WindSlowPercent").Range(i64{ 10 }, i64{ 100 }));
            schema.Fields.Add(Price("BaseCost"));
            schema.Fields.Add(Price("CostPerMetre"));
            // The line's engineering (#1741, Lifts/KestrelLiftLine.h): what the
            // build tool's assisted tower placement keeps to, and what it refuses.
            // Surface: the steepest ground the riders are pulled up; aerial: the
            // steepest rope chord between two supports. Over a 10 m baseline.
            schema.Fields.Add(F::Number("MaxGradientPercent").Range(1.0, 300.0));
            // Horizontal metres between two supports (stations and towers).
            schema.Fields.Add(F::Number("MinSpanMetres").Range(1.0, 1000.0));
            schema.Fields.Add(F::Number("MaxSpanMetres").Range(1.0, 5000.0));
            // The rope's height above the ground at a station, and a tower's
            // height from its base (pivot) to where the rope runs over it.
            schema.Fields.Add(F::Number("StationRopeHeightMetres").Range(0.1, 50.0));
            schema.Fields.Add(F::Number("MinTowerHeightMetres").Range(0.1, 100.0));
            schema.Fields.Add(F::Number("MaxTowerHeightMetres").Range(0.1, 100.0));
            // The loaded rope's least and the empty rope's greatest height above
            // the ground between supports: riders clear the ground, and a T-bar's
            // hanger or a chair's evacuation reaches it.
            schema.Fields.Add(F::Number("MinRopeClearanceMetres").Range(0.0, 100.0));
            schema.Fields.Add(F::Number("MaxRopeClearanceMetres").Range(0.1, 200.0));
            // The loaded rope's catenary parameter (horizontal tension over weight
            // per metre): its sag at mid-span is about span² / (8 x this).
            schema.Fields.Add(F::Number("CatenaryMetres").Range(10.0, 100'000.0));
            // The carrier envelope a crossing is checked against. Aerial: how far a
            // loaded carrier reaches below the rope; surface: how high a standing
            // rider reaches above the ground. Swing tilts it sideways in wind.
            schema.Fields.Add(F::Number("CarrierDropMetres").Range(0.0, 50.0));
            schema.Fields.Add(F::Number("SwingDegrees").Range(0.0, 45.0));
            // The vertical gap a crossing needs between the upper line's lowest
            // carrier and the lower line's highest point (AUD-23).
            schema.Fields.Add(F::Number("CrossingClearanceMetres").Range(0.0, 100.0));
            // The steepest ground a tower stands on, along the line.
            schema.Fields.Add(F::Number("MaxTowerSlopePercent").Range(1.0, 1000.0));
            // The line's corridor: half its width, which buildings and other
            // lifts' towers keep out of.
            schema.Fields.Add(F::Number("CorridorHalfWidthMetres").Range(0.5, 50.0));
            // The packed track riders are drawn up in, under the rope going up. None for a chair.
            schema.Fields.Add(F::Number("TrackWidthMetres").Range(0.0, 10.0).Presentation().Optional(ContentValue::MakeNumber(0.0)));
            schema.Fields.Add(Price("CostPerTower"));
            // The level ground a station stands on, across and along the line, and
            // the steepest ground it is levelled on.
            schema.Fields.Add(F::Number("StationPadWidthMetres").Range(1.0, 50.0));
            schema.Fields.Add(F::Number("StationPadLengthMetres").Range(1.0, 50.0));
            schema.Fields.Add(F::Number("MaxStationSlopePercent").Range(1.0, 300.0));
            // The ground cleared of trees at each station, where its guests queue,
            // board and leave: metres from the station to each edge, looking up the
            // line. The queue and the way out make them uneven.
            for (const std::string_view station : { "Bottom", "Top" })
            {
                for (const std::string_view side : { "Downhill", "Uphill", "Left", "Right" })
                    schema.Fields.Add(F::Number(std::format("{}Clear{}Metres", station, side)).Range(1.0, 100.0));
            }
            schema.Fields.Add(F::ReferenceList("RequiresTech", kTechNode).Optional(ContentValue::MakeReferenceList()));
            return schema;
        }

        // A construction record of a kind other than a building or a lift (#1990):
        // its price is BaseCost plus UnitCost for each whole unit of its size.
        // The unit follows the kind: a metre of trail centre line, a cubic metre
        // of ground moved by grading (cut plus fill), a square metre of forest
        // cleared.
        ContentTypeSchema Work()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kWork);
            schema.Version = 1;
            schema.IdPrefix = "kestrel.work.";
            schema.Fields.Add(F::String("Name").Presentation());
            schema.Fields.Add(F::Enum("Kind", { "Trail", "Grade", "Clear" }));
            schema.Fields.Add(Price("BaseCost"));
            schema.Fields.Add(Price("UnitCost"));
            schema.Fields.Add(F::ReferenceList("RequiresTech", kTechNode).Optional(ContentValue::MakeReferenceList()));
            return schema;
        }

        // How the ground under a building or a lift station is levelled (#2157).
        ContentTypeSchema Pad()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kPad);
            schema.Version = 1;
            schema.IdPrefix = "kestrel.pad.";
            schema.Fields.Add(F::String("Name").Presentation());
            // One Work of kind Grade, whose UnitCost prices each cubic metre.
            schema.Fields.Add(F::ReferenceList("Grading", kWork));
            // One Work of kind Clear, whose UnitCost prices each square metre of
            // forest cleared at a lift's stations.
            schema.Fields.Add(F::ReferenceList("Clearing", kWork));
            // Level metres around the footprint.
            schema.Fields.Add(F::Number("MarginMetres").Range(0.0, 20.0));
            // The steepest bank between the level ground and the mountain.
            schema.Fields.Add(F::Number("MaxBankPercent").Range(10.0, 300.0));
            // The deepest cut and the highest fill inside the margin.
            schema.Fields.Add(F::Number("MaxCutMetres").Range(0.1, 50.0));
            schema.Fields.Add(F::Number("MaxFillMetres").Range(0.1, 50.0));
            return schema;
        }

        ContentTypeSchema PisteRule()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kPisteRule);
            schema.Version = 3;
            schema.IdPrefix = "kestrel.piste_rule.";
            schema.Fields.Add(F::String("Name").Presentation());
            // Regional grouping is a content identifier so adding a
            // convention does not require changing the module.
            schema.Fields.Add(F::String("Convention"));
            // Easiest first within its convention.
            schema.Fields.Add(F::Integer("Rank").Range(i64{ 1 }, i64{ 10 }));
            // The steepest sustained gradient, in percent, a piste may have and
            // still be assessed at this class: the mean over SustainedMetres. A
            // stretch of ShortMetres may be steeper, up to ShortGradientPercent
            // (KestrelPisteGrade.h); 0 allows no such exception.
            schema.Fields.Add(F::Number("MaxGradientPercent").Range(0.0, 200.0));
            schema.Fields.Add(F::Number("SustainedMetres").Range(5.0, 1'000.0).Optional(ContentValue::MakeNumber(100.0)));
            schema.Fields.Add(F::Number("ShortGradientPercent").Range(0.0, 200.0).Optional(ContentValue::MakeNumber(0.0)));
            schema.Fields.Add(F::Number("ShortMetres").Range(5.0, 1'000.0).Optional(ContentValue::MakeNumber(25.0)));
            // The snow a run of this class needs at its thinnest place: it closes
            // below CloseSnowCm and opens again at OpenSnowCm (#2169).
            schema.Fields.Add(F::Integer("OpenSnowCm").Range(i64{ 3 }, i64{ 1'000 }).Optional(ContentValue::MakeInteger(30)));
            schema.Fields.Add(F::Integer("CloseSnowCm").Range(i64{ 3 }, i64{ 1'000 }).Optional(ContentValue::MakeInteger(15)));
            schema.Fields.Add(F::Integer("MinimumWidthCm").Range(i64{ 0 }, i64{ std::numeric_limits<u32>::max() }).Optional(ContentValue::MakeInteger(0)));
            schema.Fields.Add(F::Vec4("Color").Range(0.0, 1.0).Presentation().Optional(ContentValue::MakeVec4(0.5, 0.5, 0.5, 1.0)));
            return schema;
        }

        ContentTypeSchema TechNode()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kTechNode);
            schema.Version = 2;
            schema.IdPrefix = "kestrel.tech.";
            schema.Fields.Add(F::String("Name").Presentation());
            // For the Research page: the row it stands in, in the order the rows are first named, and what it brings, one or two sentences.
            schema.Fields.Add(F::String("Branch").Presentation().Optional(ContentValue::MakeString("Other")));
            schema.Fields.Add(F::String("About").Presentation().Optional(ContentValue::MakeString("Nobody has described it yet.")));
            // Whether the Research page lists it. False while nothing it unlocks has an effect in the game.
            schema.Fields.Add(F::Bool("Offered").Presentation().Optional(ContentValue::MakeBool(true)));
            // The first year the node can be researched.
            schema.Fields.Add(F::Integer("Year").Range(i64{ 1900 }, i64{ 2100 }));
            schema.Fields.Add(Price("ResearchCost"));
            schema.Fields.Add(F::ReferenceList("Prerequisites", kTechNode).Acyclic().Optional(ContentValue::MakeReferenceList()));
            return schema;
        }

        // Domain ski passes (#1751, E-03, EXP-07): day and season passes priced by the
        // player in 1950s money (D-8: whole units scaled x100 to minor units).
        ContentTypeSchema PassProduct()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kPassProduct);
            schema.Version = 1;
            schema.IdPrefix = "kestrel.pass.";
            schema.Fields.Add(F::String("Name").Presentation());
            schema.Fields.Add(F::Enum("Kind", { "Day", "Season" }));
            schema.Fields.Add(F::Integer("DefaultPrice").Range(i64{ 0 }, Economy::kMaxPassPriceWhole).ScaleIntegerBy(Ledger::kMinorUnitsPerWhole));
            schema.Fields.Add(F::Integer("ReferencePrice").Range(i64{ 1 }, kMaxPrice).ScaleIntegerBy(Ledger::kMinorUnitsPerWhole));
            schema.Fields.Add(F::Integer("ExpectedVisitsPerSeason").Range(i64{ 1 }, i64{ 366 }));
            schema.Fields.Add(F::Integer("ElasticityBasisPoints").Range(i64{ 1 }, i64{ 100'000 }));
            return schema;
        }

        // Borrowing facilities (#1751, E-08, AUD-11, EXP-07, EXP-10).
        ContentTypeSchema LoanProduct()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kLoanProduct);
            schema.Version = 1;
            schema.IdPrefix = "kestrel.loan.";
            schema.Fields.Add(F::String("Name").Presentation());
            schema.Fields.Add(F::Enum("Availability", { "Standard", "Distress" }));
            schema.Fields.Add(F::Integer("AnnualInterestBasisPoints").Range(i64{ 0 }, i64{ 10'000 }));
            schema.Fields.Add(F::Integer("TermMonths").Range(i64{ 1 }, i64{ 600 }));
            schema.Fields.Add(F::Integer("MinDraw").Range(i64{ 1 }, kMaxPrice).ScaleIntegerBy(Ledger::kMinorUnitsPerWhole));
            schema.Fields.Add(F::Integer("MaxPrincipal").Range(i64{ 1 }, kMaxPrice).ScaleIntegerBy(Ledger::kMinorUnitsPerWhole));
            return schema;
        }

        // Demand, returning-guest and distress tunables (#1751, G-03, AUD-11).
        // Every value is an EXP-05 / EXP-07 / EXP-10 placeholder proposal in data.
        ContentTypeSchema EconomyModel()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kEconomyModel);
            schema.Version = 3;
            schema.Fields.Add(F::Integer("OperatorHourlyWage").Range(i64{ 1 }, kMaxOperatorWage / Ledger::kMinorUnitsPerWhole).ScaleIntegerBy(Ledger::kMinorUnitsPerWhole));
            schema.IdPrefix = "kestrel.economy.";
            schema.Fields.Add(F::String("Name").Presentation());
            schema.Fields.Add(F::Integer("BaseDailyCandidates").Range(i64{ 0 }, i64{ 1'000'000 }));
            schema.Fields.Add(F::Integer("SeasonPassCandidates").Range(i64{ 0 }, i64{ 1'000'000 }));
            schema.Fields.Add(F::Integer("BeginnerSharePercent").Range(i64{ 0 }, i64{ 100 }));
            schema.Fields.Add(F::Integer("IntermediateSharePercent").Range(i64{ 0 }, i64{ 100 }));
            schema.Fields.Add(F::Integer("NoVisitUtility").Range(i64{ -1'000 }, i64{ 1'000 }));
            schema.Fields.Add(F::Integer("BaseVisitUtility").Range(i64{ -1'000 }, i64{ 1'000 }));
            schema.Fields.Add(F::Integer("MatchedTerrainUtility").Range(i64{ 0 }, i64{ 200 }));
            schema.Fields.Add(F::Integer("CapacityReferenceRidersPerHour").Range(i64{ 1 }, i64{ 100'000 }));
            schema.Fields.Add(F::Integer("CapacityUtilityMax").Range(i64{ 0 }, i64{ 200 }));
            schema.Fields.Add(F::Integer("DailyNoisePoints").Range(i64{ 0 }, i64{ 64 }));
            schema.Fields.Add(F::Integer("SatisfiedReturnThreshold").Range(i64{ 0 }, i64{ 1'000 }));
            schema.Fields.Add(F::Integer("ReturnRateBasisPoints").Range(i64{ 0 }, i64{ 10'000 }));
            schema.Fields.Add(F::Integer("ReturnDailyVisitBasisPoints").Range(i64{ 0 }, i64{ 10'000 }));
            schema.Fields.Add(F::Integer("ReturnLoyaltyUtility").Range(i64{ 0 }, i64{ 200 }));
            schema.Fields.Add(F::Integer("SeasonPassDailyVisitBasisPoints").Range(i64{ 0 }, i64{ 10'000 }));
            schema.Fields.Add(F::Integer("PriceMoodPenaltyPerReference").Range(i64{ 0 }, i64{ 500 }));
            schema.Fields.Add(F::Integer("GoodSnowWaterMm").Range(i64{ 1 }, i64{ 10'000 }));
            schema.Fields.Add(F::Integer("MinSkiableSnowWaterMm").Range(i64{ 0 }, i64{ 10'000 }));
            schema.Fields.Add(F::Integer("PowderSnowUtility").Range(i64{ 0 }, i64{ 200 }));
            schema.Fields.Add(F::Integer("ThinSnowPenalty").Range(i64{ 0 }, i64{ 200 }));
            schema.Fields.Add(F::Number("StormWindMetresPerSecond").Range(0.1, 100.0));
            schema.Fields.Add(F::Number("ColdDayCelsius").Range(-100.0, 50.0));
            schema.Fields.Add(F::Number("RainTemperatureCelsius").Range(-20.0, 50.0));
            schema.Fields.Add(F::Integer("BadWeatherPenalty").Range(i64{ 0 }, i64{ 200 }));
            schema.Fields.Add(F::Integer("ClearWeatherBonus").Range(i64{ 0 }, i64{ 200 }));
            schema.Fields.Add(F::Integer("WeekdayDemandBp").Range(i64{ 0 }, i64{ 50'000 }));
            schema.Fields.Add(F::Integer("FridayDemandBp").Range(i64{ 0 }, i64{ 50'000 }));
            schema.Fields.Add(F::Integer("SaturdayDemandBp").Range(i64{ 0 }, i64{ 50'000 }));
            schema.Fields.Add(F::Integer("SundayDemandBp").Range(i64{ 0 }, i64{ 50'000 }));
            schema.Fields.Add(F::Integer("EarlySeasonDemandBp").Range(i64{ 0 }, i64{ 50'000 }));
            schema.Fields.Add(F::Integer("PeakSeasonDemandBp").Range(i64{ 0 }, i64{ 50'000 }));
            schema.Fields.Add(F::Integer("SpringSeasonDemandBp").Range(i64{ 0 }, i64{ 50'000 }));
            schema.Fields.Add(Price("MaxStandardDebt"));
            schema.Fields.Add(Price("IlliquidityCashThreshold"));
            schema.Fields.Add(Price("SoftDistressCreditLimit"));
            schema.Fields.Add(F::Integer("DistressGraceMonths").Range(i64{ 1 }, i64{ 120 }));
            // Word of mouth (#2293).
            schema.Fields.Add(F::Integer("KnownLeastBasisPoints").Range(i64{ 0 }, i64{ 10'000 }));
            schema.Fields.Add(F::Integer("WordPoorSatisfaction").Range(i64{ 0 }, i64{ 999 }));
            schema.Fields.Add(F::Integer("WordGoodSatisfaction").Range(i64{ 1 }, i64{ 1'000 }));
            schema.Fields.Add(F::Integer("WordOfMouthDays").Range(i64{ 1 }, i64{ 1'000 }));
            schema.Fields.Add(F::Integer("WordOfMouthGuests").Range(i64{ 1 }, i64{ 1'000'000 }));
            return schema;
        }

        // The ski school's rules (#1859, G-13, AUD-25). Every value is an EXP-05 /
        // EXP-07 placeholder proposal in data.
        ContentTypeSchema SkiSchoolModel()
        {
            constexpr i64 maxLesson = SkiSchool::kMaxLessonPrice / Ledger::kMinorUnitsPerWhole;
            ContentTypeSchema schema;
            schema.Type = FString(kSkiSchoolModel);
            schema.Version = 1;
            schema.IdPrefix = "kestrel.ski_school.";
            schema.Fields.Add(F::String("Name").Presentation());
            schema.Fields.Add(Price("DefaultLessonPrice", maxLesson));
            // What a lesson is worth to a guest who wants one most and needs it most.
            schema.Fields.Add(Price("LessonWorth", maxLesson));
            schema.Fields.Add(Price("InstructorHourlyWage", kMaxOperatorWage / Ledger::kMinorUnitsPerWhole));
            // Pupils an instructor teaches at once.
            schema.Fields.Add(F::Integer("GroupSize").Range(i64{ 1 }, i64{ SkiSchool::kMaxGroup }));
            // Instructors at each school: a new one's, and the most it employs.
            schema.Fields.Add(F::Integer("DefaultInstructors").Range(i64{ 0 }, i64{ SkiSchool::kMaxInstructors }));
            schema.Fields.Add(F::Integer("MaxInstructors").Range(i64{ 1 }, i64{ SkiSchool::kMaxInstructors }));
            schema.Fields.Add(F::Integer("LessonMinutes").Range(i64{ 1 }, i64{ 480 }));
            // Skill points (0 to 1000) a lesson gives a first-day skier on good snow.
            // It falls evenly to nothing at SkillCeiling, which no lesson passes, and is
            // cut where it would open two harder classes of run at once (SkiSchool::GainOf).
            schema.Fields.Add(F::Integer("MaxSkillGain").Range(i64{ 0 }, i64{ SkiSchool::kMaxSkillGain }));
            schema.Fields.Add(F::Integer("SkillCeiling").Range(i64{ 1 }, i64{ SkiSchool::kMaxSkillCeiling }));
            // The share of that gain left on ice, crud, slush or wet snow.
            schema.Fields.Add(F::Integer("PoorSnowGainPercent").Range(i64{ 0 }, i64{ 100 }));
            // Mood points (0 to 1000) a finished lesson adds.
            schema.Fields.Add(F::Integer("MoodGain").Range(i64{ 0 }, i64{ 200 }));
            return schema;
        }

        ContentTypeSchema ClimateMonth()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kClimateMonth);
            schema.Version = 2;
            schema.IdPrefix = "kestrel.climate.";
            schema.Fields.Add(F::Number("MeanTemperatureC").Range(-100.0, 70.0));
            schema.Fields.Add(F::Number("MeanMinimumC").Range(-100.0, 70.0));
            schema.Fields.Add(F::Number("MeanMaximumC").Range(-100.0, 70.0));
            schema.Fields.Add(F::Number("PrecipitationMm").Range(0.0, 10000.0));
            schema.Fields.Add(F::Number("WetDays").Range(0.0, 31.0));
            schema.Fields.Add(F::Number("WindMetresPerSecond").Range(0.0, 100.0));
            schema.Fields.Add(F::Number("RelativeHumidity").Range(0.0, 1.0));
            schema.Fields.Add(F::Number("DailyTemperatureAmplitudeC").Range(0.0, 60.0));
            schema.Fields.Add(F::Number("SeasonalTemperatureAmplitudeC").Range(0.0, 30.0));
            schema.Fields.Add(F::Number("SharedTemperatureWeight").Range(0.0, 1.0));
            schema.Fields.Add(F::Number("WetTemperatureContrastC").Range(-20.0, 20.0));
            schema.Fields.Add(F::Number("AmountTemperatureContrastC").Range(-20.0, 20.0));
            schema.Fields.Add(F::Number("ColdPrecipitationScale").Range(0.01, 4.0));
            schema.Fields.Add(F::Number("WarmPrecipitationScale").Range(0.01, 4.0));
            return schema;
        }

        ContentTypeSchema ClimateStation()
        {
            ContentTypeSchema schema;
            schema.Type = FString(kClimateStation);
            schema.Version = 1;
            schema.IdPrefix = "kestrel.climate.";
            schema.Fields.Add(F::Number("AltitudeMetres").Range(-12000.0, 12000.0));
            schema.Fields.Add(F::Number("GustFactor").Range(1.0, 10.0));
            for (u32 sector = 0; sector < 8; ++sector)
            {
                schema.Fields.Add(F::Integer(std::format("DryWind{}", sector)).Range(i64{ 0 }, i64{ 100 }));
                schema.Fields.Add(F::Integer(std::format("WetWind{}", sector)).Range(i64{ 0 }, i64{ 100 }));
            }
            return schema;
        }
    } // namespace

    TArray<ContentTypeSchema> MakeSchemas()
    {
        TArray<ContentTypeSchema> schemas;
        schemas.Add(Building());
        schemas.Add(LiftType());
        schemas.Add(Work());
        schemas.Add(Pad());
        schemas.Add(PisteRule());
        schemas.Add(TechNode());
        schemas.Add(PassProduct());
        schemas.Add(LoanProduct());
        schemas.Add(EconomyModel());
        schemas.Add(SkiSchoolModel());
        schemas.Add(ClimateMonth());
        schemas.Add(ClimateStation());
        return schemas;
    }

    void RegisterContent(GameModuleRegistry& registry)
    {
        registry.SetContentScheme(std::string(kScheme));
        for (ContentTypeSchema& schema : MakeSchemas())
            registry.AddContentType(std::move(schema));
    }

    Ref<ContentDatabase> ForScene(const Scene& scene, std::string* outReason)
    {
        const auto content = GameModuleHost::GetSceneContent(scene);
        if (content && content->Database)
        {
            return content->Database;
        }
        if (outReason)
            *outReason = content ? content->Reason.ToStdString() : "This world has no pinned game content.";
        return nullptr;
    }
} // namespace Kestrel::Content
