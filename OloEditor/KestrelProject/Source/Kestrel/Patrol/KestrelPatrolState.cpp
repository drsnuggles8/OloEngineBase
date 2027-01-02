#include "OloEnginePCH.h"

#include "Kestrel/Patrol/KestrelPatrol.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

// The patrol's save block, digest section and state views (#1857).

namespace Kestrel::Patrol
{
    using namespace OloEngine;

    namespace
    {
        using Component = KestrelPatrolComponent;

        // 1: the policies, the crew, the open calls, the runs' sweeps, control work,
        //    two days of response times and the wages owed (#1857).
        constexpr u32 kSaveVersion = 1;
        constexpr u32 kMaxRecords = 1u << 20;
        constexpr u32 kTaskBytes = 5 * 8 + 4 + 2 * 4 + 4 + 3 * 8 + 4 + 2;
        constexpr u32 kPatrollerBytes = 4 * 8 + 1;
        constexpr u32 kRunBytes = 2 * 8 + 2;
        constexpr u32 kControlBytes = 2 * 8;

        // An enum as its u8, refused on load when it names no value.
        template<typename Enum>
        void SerializeEnum(FArchive& ar, Enum& value)
        {
            u8 raw = static_cast<u8>(value);
            ar << raw;
            if (!ar.IsLoading())
                return;
            if (raw >= static_cast<u8>(Enum::Count))
                ar.SetError();
            else
                value = static_cast<Enum>(raw);
        }

        template<typename Record, typename Fields>
        void SerializeRecords(FArchive& ar, TArray<Record>& records, u32 most, u32 bytes, Fields fields)
        {
            if (ar.IsError())
                return;
            u32 count = static_cast<u32>(records.Num());
            ar << count;
            if (ar.IsLoading())
            {
                if (ar.IsError() || count > most || !CountFitsRemainingBytes(ar, static_cast<u64>(count) * bytes))
                {
                    ar.SetError();
                    return;
                }
                records.Reset();
                records.SetNum(static_cast<i32>(count));
            }
            for (Record& record : records)
            {
                fields(record);
                if (ar.IsError())
                    return;
            }
        }

        void SerializeDay(FArchive& ar, ResponseDay& day)
        {
            ar << day.Reached << day.OutsideHelp << day.WaitedSeconds << day.WorstSeconds;
        }

        bool Consistent(const ResponseDay& day)
        {
            // All waits together are at least the worst and at most as many of it as were reached,
            // and none is longer than outside help takes.
            const u64 worst = day.WorstSeconds;
            return day.OutsideHelp <= day.Reached && worst <= day.WaitedSeconds && worst <= Tuning::kOutsideHelpSeconds &&
                   (worst == 0 ? day.WaitedSeconds == 0 : day.WaitedSeconds / worst + (day.WaitedSeconds % worst != 0 ? 1 : 0) <= day.Reached);
        }

        // Why the loaded patrol could not have been written by this module, or empty.
        std::string_view CheckLoaded(const Component& patrol)
        {
            if (patrol.Patrollers > kMaxPatrollers || patrol.Sweeps >= static_cast<u32>(SweepPolicy::Count) || patrol.NextTask == 0)
                return "its policy is out of range";
            if (patrol.WageRemainder >= 3'600 || patrol.WagesToday < 0 || patrol.UnpostedWages < 0)
                return "its wages are out of range";
            if (!Consistent(patrol.Today) || !Consistent(patrol.Yesterday))
                return "its response times do not add up";
            const auto crew = static_cast<u32>(patrol.Crew.Num());
            for (i32 i = 0; i < patrol.Tasks.Num(); ++i)
            {
                const Task& task = patrol.Tasks[i];
                if (task.Id == 0 || task.Id >= patrol.NextTask || (i > 0 && patrol.Tasks[i - 1].Id >= task.Id))
                    return "its calls are not in ID order";
                if (task.State == TaskState::Waiting ? task.Patroller != 0 || task.ReachedAt != 0 || task.DoneAt != 0
                                                     : task.Patroller > crew || task.ReachedAt < task.ReportedAt)
                    return "a call's times or patroller are inconsistent";
                if (task.State == TaskState::Working ? task.DoneAt < task.ReachedAt : task.DoneAt != 0)
                    return "a call's end is inconsistent";
                if (task.Patroller != 0)
                {
                    const Patroller& patroller = patrol.Crew[static_cast<i32>(task.Patroller) - 1];
                    const Duty duty = task.Kind == TaskKind::AvalancheControl ? Duty::Controlling : Duty::Rescuing;
                    if (patroller.Does != duty || patroller.Subject != task.Id)
                        return "a call and its patroller do not name each other";
                }
                else if (task.State == TaskState::OnTheWay || (task.State == TaskState::Working && task.Kind == TaskKind::AvalancheControl))
                    return "a call is answered by nobody";
            }
            for (i32 i = 0; i < patrol.Crew.Num(); ++i)
            {
                const Patroller& patroller = patrol.Crew[i];
                if (patroller.Until < patroller.Since)
                    return "a patroller is done before it began";
                if (patroller.Does == Duty::Rescuing || patroller.Does == Duty::Controlling)
                {
                    const Task* task = FindTask(patrol, patroller.Subject);
                    if (!task || task->Patroller != static_cast<u32>(i) + 1)
                        return "a patroller is on a call that does not name it";
                }
            }
            for (i32 i = 0; i < patrol.Runs.Num(); ++i)
            {
                if (patrol.Runs[i].Segment == 0 || (i > 0 && patrol.Runs[i - 1].Segment >= patrol.Runs[i].Segment))
                    return "its runs are not in ID order";
            }
            for (i32 i = 0; i < patrol.Controls.Num(); ++i)
            {
                if (patrol.Controls[i].Sector == 0 || (i > 0 && patrol.Controls[i - 1].Sector >= patrol.Controls[i].Sector))
                    return "its control work is not in sector order";
            }
            return {};
        }

        void SerializeSave(FArchive& ar, Component& patrol)
        {
            u32 version = kSaveVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveVersion)
            {
                OLO_ERROR("[Kestrel.Patrol] The save's ski patrol is format {}; this build reads format {}. The load is refused: load a save "
                          "made by this build, or start a new game.",
                          version, kSaveVersion);
                patrol = {};
                ar.SetError();
                return;
            }
            ar << patrol.AutomaticCrew << patrol.Patrollers << patrol.Sweeps << patrol.Started << patrol.NextTask;
            SerializeDay(ar, patrol.Today);
            SerializeDay(ar, patrol.Yesterday);
            ar << patrol.WageRemainder << patrol.WagesToday << patrol.UnpostedWages;
            SerializeRecords(ar, patrol.Crew, kMaxPatrollers, kPatrollerBytes, [&](Patroller& patroller)
                             {
                                 ar << patroller.At << patroller.Since << patroller.Until << patroller.Subject;
                                 SerializeEnum(ar, patroller.Does); });
            SerializeRecords(ar, patrol.Tasks, kMaxTasks, kTaskBytes, [&](Task& task)
                             {
                                 ar << task.Id << task.Subject << task.Segment << task.Node << task.End << task.BeyondSeconds << task.X << task.Z;
                                 ar << task.WorkSeconds << task.ReportedAt << task.ReachedAt << task.DoneAt << task.Patroller;
                                 SerializeEnum(ar, task.Kind);
                                 SerializeEnum(ar, task.State); });
            SerializeRecords(ar, patrol.Runs, kMaxRecords, kRunBytes, [&](RunSweep& run)
                             {
                                 ar << run.Segment << run.At;
                                 SerializeEnum(ar, run.Order);
                                 SerializeEnum(ar, run.State); });
            SerializeRecords(ar, patrol.Controls, kMaxRecords, kControlBytes, [&](ControlRecord& record)
                             { ar << record.Sector << record.DoneAt; });
            if (!ar.IsLoading())
                return;
            if (const std::string_view problem = ar.IsError() ? "the block is truncated or malformed" : CheckLoaded(patrol); !problem.empty())
            {
                OLO_ERROR("[Kestrel.Patrol] The save's ski patrol is inconsistent ({}); the load is refused.", problem);
                patrol = {};
                ar.SetError();
                return;
            }
            patrol.Ways = {};
            patrol.CrewNumbers.Reset();
            while (patrol.CrewNumbers.Num() < patrol.Crew.Num())
                patrol.CrewNumbers.Add(++patrol.LastCrewNumber);
            ++patrol.Revision;
        }

        void Publish(Scene& scene, Timestep)
        {
            Component* patrol = Find(scene);
            if (!patrol)
                return;
            auto& views = scene.GetGameState().Views;
            const auto* site = Construction::Find(scene);
            const std::array<u64, 2> world{ PisteNetwork::RevisionOf(scene), site ? site->Revision : 0 };
            if (patrol->PublishedRevision == patrol->Revision && patrol->PublishedWorld == world && views.GetVersion(kView) != 0)
                return;
            // A loaded game, or a piste built or opened at night, has no plan until the patrol's next
            // tick: the crew it hires is shown, and stepped from by the player's keys, before that,
            // and how soon the crew on duty is at each run.
            (void)RefreshPlan(scene, patrol->Ways, Clock::Now(scene));
            if (const u32 hired = CrewFor(*patrol); !patrol->Crew.IsEmpty() && patrol->Ways.PostedCrew != hired)
                PlacePosts(scene, patrol->Ways, hired);
            // The patrol notes a new run when its shift begins. The player can give its orders
            // before that, so every ski run of the network has a row.
            const auto* network = PisteNetwork::Find(scene);
            TArray<RunSweep> shown = patrol->Runs;
            if (network)
            {
                for (const auto& [id, segment] : network->GetGraph().Segments)
                {
                    if (segment.Kind == PisteNetwork::SegmentKind::Ski && !FindRun(*patrol, id))
                        shown.Add(RunSweep{ id });
                }
                std::ranges::sort(shown, {}, &RunSweep::Segment);
            }
            auto row = views.BeginPublish(kView, 1);
            auto tasks = views.BeginPublish(kTasksView, static_cast<u32>(patrol->Tasks.Num()));
            auto runs = views.BeginPublish(kRunsView, static_cast<u32>(shown.Num()));
            if (!row.IsValid() || !tasks.IsValid() || !runs.IsValid())
            {
                if (!std::exchange(patrol->ViewErrorReported, true))
                    OLO_ERROR("[Kestrel.Patrol] The active module does not declare the {} views; the ski patrol cannot be shown.", kView);
                return;
            }
            const auto objectOf = [network](u64 segment) -> u64
            {
                if (!network)
                    return 0;
                const auto found = network->GetGraph().Segments.find(segment);
                return found != network->GetGraph().Segments.end() ? found->second.ConstructionObject : 0;
            };

            {
                const auto segments = runs.Column<u64>("Segment");
                const auto objects = runs.Column<u64>("Object");
                const auto orders = runs.Column<u32>("Order");
                const auto states = runs.Column<u32>("State");
                const auto at = runs.Column<u64>("At");
                const auto held = runs.Column<u32>("Held");
                const auto cover = runs.Column<u32>("CoverSeconds");
                const auto& open = patrol->Ways.Runs;
                i32 next = 0;
                u32 waiting = 0;
                for (i32 i = 0; i < shown.Num(); ++i)
                {
                    const RunSweep& run = shown[i];
                    while (next < open.Num() && open[next].Segment < run.Segment)
                        ++next;
                    const bool planned = next < open.Num() && open[next].Segment == run.Segment;
                    segments[i] = run.Segment;
                    objects[i] = objectOf(run.Segment);
                    orders[i] = static_cast<u32>(run.Order);
                    states[i] = static_cast<u32>(run.State);
                    at[i] = run.At;
                    held[i] = run.State != SweepState::Closed && HoldsRun(*patrol, run.Segment) ? 1u : 0u;
                    waiting += held[i];
                    cover[i] = planned && !patrol->Crew.IsEmpty() ? open[next].CoverSeconds : kNoWay;
                }
                row.Column<u32>("RunsHeld")[0] = waiting;
            }

            u32 unattended = 0;
            u64 nextHelp = 0;
            bool fromOutside = false;
            {
                const auto ids = tasks.Column<u64>("TaskId");
                const auto kinds = tasks.Column<u32>("Kind");
                const auto states = tasks.Column<u32>("State");
                const auto segments = tasks.Column<u64>("Segment");
                const auto objects = tasks.Column<u64>("Object");
                const auto reported = tasks.Column<u64>("ReportedAt");
                const auto reached = tasks.Column<u64>("ReachedAt");
                const auto done = tasks.Column<u64>("DoneAt");
                const auto help = tasks.Column<u64>("HelpAt");
                const auto patrollers = tasks.Column<u32>("Patroller");
                for (i32 i = 0; i < patrol->Tasks.Num(); ++i)
                {
                    const Task& task = patrol->Tasks[i];
                    ids[i] = task.Id;
                    kinds[i] = static_cast<u32>(task.Kind);
                    states[i] = static_cast<u32>(task.State);
                    segments[i] = task.Segment;
                    objects[i] = objectOf(task.Segment);
                    reported[i] = task.ReportedAt;
                    reached[i] = task.ReachedAt;
                    done[i] = task.DoneAt;
                    patrollers[i] = task.Patroller;
                    help[i] = 0;
                    if (task.Kind == TaskKind::AvalancheControl || task.State == TaskState::Working)
                        continue;
                    ++unattended;
                    const Help coming = HelpOf(task);
                    help[i] = coming.At;
                    if (nextHelp == 0 || coming.At < nextHelp)
                    {
                        nextHelp = coming.At;
                        fromOutside = coming.Outside;
                    }
                }
            }

            const auto crew = static_cast<u32>(patrol->Crew.Num());
            const auto busy = static_cast<u32>(std::ranges::count_if(patrol->Crew, [](const Patroller& patroller)
                                                                     { return patroller.Does != Duty::Idle && patroller.Does != Duty::Moving; }));
            row.Column<u32>("AutomaticCrew")[0] = patrol->AutomaticCrew ? 1u : 0u;
            row.Column<u32>("Patrollers")[0] = patrol->Patrollers;
            row.Column<u32>("Hired")[0] = CrewFor(*patrol);
            row.Column<u32>("OnDuty")[0] = crew;
            row.Column<u32>("Busy")[0] = busy;
            row.Column<u32>("Sweeps")[0] = patrol->Sweeps;
            row.Column<i64>("HourlyWage")[0] = patrol->Ways.HourlyWage;
            row.Column<i64>("WagesToday")[0] = patrol->WagesToday;
            row.Column<i64>("UnpostedWages")[0] = patrol->UnpostedWages;
            row.Column<u32>("Casualties")[0] = unattended;
            row.Column<u64>("NextHelpAt")[0] = nextHelp;
            row.Column<u32>("NextHelpFromOutside")[0] = fromOutside ? 1u : 0u;
            row.Column<u64>("ReachedToday")[0] = patrol->Today.Reached;
            row.Column<u64>("OutsideHelpToday")[0] = patrol->Today.OutsideHelp;
            row.Column<u32>("AverageResponseToday")[0] = patrol->Today.AverageSeconds();
            row.Column<u32>("WorstResponseToday")[0] = patrol->Today.WorstSeconds;
            row.Column<u64>("ReachedYesterday")[0] = patrol->Yesterday.Reached;
            row.Column<u64>("OutsideHelpYesterday")[0] = patrol->Yesterday.OutsideHelp;
            row.Column<u32>("AverageResponseYesterday")[0] = patrol->Yesterday.AverageSeconds();
            row.Column<u32>("WorstResponseYesterday")[0] = patrol->Yesterday.WorstSeconds;
            patrol->PublishedRevision = patrol->Revision;
            patrol->PublishedWorld = world;
        }

        void DigestDay(CanonicalHasher& hasher, const ResponseDay& day)
        {
            hasher.WriteU64(day.Reached);
            hasher.WriteU64(day.OutsideHelp);
            hasher.WriteU64(day.WaitedSeconds);
            hasher.WriteU32(day.WorstSeconds);
        }
    } // namespace

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        const Component* patrol = Find(scene);
        hasher.WriteU8(patrol ? 1 : 0);
        if (!patrol)
            return;
        hasher.WriteBool(patrol->AutomaticCrew);
        hasher.WriteU32(patrol->Patrollers);
        hasher.WriteU32(patrol->Sweeps);
        hasher.WriteBool(patrol->Started);
        hasher.WriteU64(patrol->NextTask);
        DigestDay(hasher, patrol->Today);
        DigestDay(hasher, patrol->Yesterday);
        hasher.WriteU64(patrol->WageRemainder);
        hasher.WriteI64(patrol->WagesToday);
        hasher.WriteI64(patrol->UnpostedWages);
        hasher.WriteU64(static_cast<u64>(patrol->Crew.Num()));
        for (const Patroller& patroller : patrol->Crew)
        {
            hasher.WriteU64(patroller.At);
            hasher.WriteU64(patroller.Since);
            hasher.WriteU64(patroller.Until);
            hasher.WriteU64(patroller.Subject);
            hasher.WriteU8(static_cast<u8>(patroller.Does));
        }
        hasher.WriteU64(static_cast<u64>(patrol->Tasks.Num()));
        for (const Task& task : patrol->Tasks)
        {
            hasher.WriteU64(task.Id);
            hasher.WriteU64(task.Subject);
            hasher.WriteU64(task.Segment);
            hasher.WriteU64(task.Node);
            hasher.WriteU64(task.End);
            hasher.WriteU32(task.BeyondSeconds);
            hasher.WriteI32(task.X);
            hasher.WriteI32(task.Z);
            hasher.WriteU32(task.WorkSeconds);
            hasher.WriteU64(task.ReportedAt);
            hasher.WriteU64(task.ReachedAt);
            hasher.WriteU64(task.DoneAt);
            hasher.WriteU32(task.Patroller);
            hasher.WriteU8(static_cast<u8>(task.Kind));
            hasher.WriteU8(static_cast<u8>(task.State));
        }
        hasher.WriteU64(static_cast<u64>(patrol->Runs.Num()));
        for (const RunSweep& run : patrol->Runs)
        {
            hasher.WriteU64(run.Segment);
            hasher.WriteU64(run.At);
            hasher.WriteU8(static_cast<u8>(run.Order));
            hasher.WriteU8(static_cast<u8>(run.State));
        }
        hasher.WriteU64(static_cast<u64>(patrol->Controls.Num()));
        for (const ControlRecord& record : patrol->Controls)
        {
            hasher.WriteU64(record.Sector);
            hasher.WriteU64(record.DoneAt);
        }
    }

    void RegisterState(GameModuleRegistry& registry)
    {
        using enum GameViewColumnType;
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddSystem(std::string(kPublishSystem), &Publish)
            .After(Ledger::kPublishSystem)
            .Reads(kStateChannel)
            .Reads(Clock::kClockChannel)
            .Writes("Kestrel.PatrolView");
        registry.AddStateView({ std::string(kView),
                                { { "AutomaticCrew", U32 },
                                  { "Patrollers", U32 },
                                  { "Hired", U32 },
                                  { "OnDuty", U32 },
                                  { "Busy", U32 },
                                  { "Sweeps", U32 },
                                  { "RunsHeld", U32 },
                                  { "HourlyWage", I64 },
                                  { "WagesToday", I64 },
                                  { "UnpostedWages", I64 },
                                  { "Casualties", U32 },
                                  { "NextHelpAt", U64 },
                                  { "NextHelpFromOutside", U32 },
                                  { "ReachedToday", U64 },
                                  { "OutsideHelpToday", U64 },
                                  { "AverageResponseToday", U32 },
                                  { "WorstResponseToday", U32 },
                                  { "ReachedYesterday", U64 },
                                  { "OutsideHelpYesterday", U64 },
                                  { "AverageResponseYesterday", U32 },
                                  { "WorstResponseYesterday", U32 } } });
        registry.AddStateView({ std::string(kTasksView),
                                { { "TaskId", U64 },
                                  { "Kind", U32 },
                                  { "State", U32 },
                                  { "Segment", U64 },
                                  { "Object", U64 },
                                  { "ReportedAt", U64 },
                                  { "ReachedAt", U64 },
                                  { "DoneAt", U64 },
                                  { "HelpAt", U64 },
                                  { "Patroller", U32 } } });
        registry.AddStateView({ std::string(kRunsView),
                                { { "Segment", U64 },
                                  { "Object", U64 },
                                  { "Order", U32 },
                                  { "State", U32 },
                                  { "At", U64 },
                                  { "Held", U32 },
                                  { "CoverSeconds", U32 } } });
    }
} // namespace Kestrel::Patrol
