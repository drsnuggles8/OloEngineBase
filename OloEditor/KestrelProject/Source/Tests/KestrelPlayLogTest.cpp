// OLO_TEST_LAYER: unit

// The play log: what a playtest's log says about the game that was played. It is driven here as the
// app shell drives it, over a first resort with its guests.

#include "OloEnginePCH.h"

#include "KestrelOpeningResort.h"

#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Playtest/PlayLog.h"
#include "Kestrel/Reputation/KestrelReputation.h"

#include "OloEngine/Core/Log.h"

#include <gtest/gtest.h>
#include <spdlog/sinks/callback_sink.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        // The "[Play]" lines written while it is alive.
        class PlayLines
        {
          public:
            PlayLines()
                : m_Sink(std::make_shared<spdlog::sinks::callback_sink_mt>([this](const spdlog::details::log_msg& message)
                                                                           {
                      const std::string_view text(message.payload.data(), message.payload.size());
                      if (text.starts_with("[Play] "))
                      {
                          std::lock_guard lock(m_Mutex);
                          m_Lines.emplace_back(text);
                      } }))
            {
                Log::Get().AttachSink(m_Sink);
            }
            ~PlayLines()
            {
                Log::Get().DetachSink(m_Sink);
            }
            PlayLines(const PlayLines&) = delete;
            PlayLines& operator=(const PlayLines&) = delete;

            [[nodiscard]] u32 Count(std::string_view part) const
            {
                std::lock_guard lock(m_Mutex);
                return static_cast<u32>(std::ranges::count_if(m_Lines, [part](const std::string& line)
                                                              { return line.contains(part); }));
            }
            [[nodiscard]] std::string All() const
            {
                std::lock_guard lock(m_Mutex);
                std::string all;
                for (const auto& line : m_Lines)
                    all += line + '\n';
                return all;
            }

          private:
            mutable std::mutex m_Mutex;
            std::vector<std::string> m_Lines;
            spdlog::sink_ptr m_Sink;
        };

        void Watch(OpeningResort& resort, PlayLog& log)
        {
            (void)resort.Valley->GetGameState().Commands.AddObserver([&log](const Scene& scene, const GameCommandRecord& record)
                                                                     { log.Command(scene, record); });
        }

        // The run drawn again a metre wider, as its sketch sends it.
        PisteNetwork::TrailCommand Wider(const Scene& scene, u64 run)
        {
            const auto& record = *std::ranges::find(Construction::Find(scene)->Records, run, &Construction::Record::Id);
            PisteNetwork::TrailCommand command;
            command.Edit = run;
            command.Work = ContentRef::FromId(record.Definition.ToView());
            command.Advertised = ContentRef::FromId(record.Trail.Advertised.ToView());
            command.From = record.Trail.From;
            command.To = record.Trail.To;
            command.Flags = Construction::IsSmoothTrail(record) ? PisteNetwork::kSmoothTrail : 0u;
            command.Count = static_cast<u32>(record.Shape.Points.Num());
            for (i32 i = 0; i < record.Shape.Points.Num(); ++i)
            {
                const glm::dvec2 centimetres = glm::round(glm::dvec2(record.Shape.Points[i]) * 100.0);
                command.Points[static_cast<sizet>(i)] = { static_cast<i32>(centimetres.x), static_cast<i32>(centimetres.y) };
                command.WidthsCm[static_cast<sizet>(i)] = record.Trail.WidthsCm[i] + 100;
            }
            std::ranges::copy(record.Trail.Name.ToView(), command.Name.begin());
            const auto preview = Construction::GetTrailPreview(scene, command);
            EXPECT_TRUE(preview.Verdict.Accepted) << preview.Verdict.Reason;
            command.QuotedCost = preview.Cost;
            command.TerrainSource = preview.Required.TerrainSource;
            command.ForestSource = preview.Required.ForestSource;
            return command;
        }
    } // namespace

    TEST(KestrelPlayLog, SaysWhatThePlayerDidByName)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        PlayLines lines;
        PlayLog log;
        Watch(resort, log);
        const std::string tow = Names::Of(*resort.Valley, resort.Tows[0]);

        const std::string run = Names::Of(*resort.Valley, resort.Runs[0]);
        resort.Apply(Construction::kClose, Construction::ObjectCommand{ resort.Runs[0] });
        EXPECT_EQ(lines.Count(""), 0u) << "nothing before the game starts:\n"
                                       << lines.All();

        log.Start(*resort.Valley, "continues 'Resort 1'");
        EXPECT_EQ(lines.Count("continues 'Resort 1'"), 1u);
        EXPECT_EQ(lines.Count("lifts running"), 1u) << lines.All();
        resort.Apply(Construction::kOpen, Construction::ObjectCommand{ resort.Runs[0] });
        EXPECT_EQ(lines.Count("opened run '" + run + "'"), 1u) << lines.All();

        Names::RenameCommand rename{ .Record = resort.Tows[0] };
        std::ranges::copy(std::string_view("Old Smoky"), rename.Name.begin());
        resort.Apply(Names::kRenameCommand, rename);
        EXPECT_EQ(lines.Count("renamed lift '" + tow + "' to 'Old Smoky'"), 1u) << lines.All();

        resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, 0 });
        EXPECT_EQ(lines.Count("speed: "), 1u) << lines.All();
        resort.Apply(Guests::kSetDayPassPriceCommand, Guests::SetDayPassPriceCommand{ 450 });
        EXPECT_EQ(lines.Count("day pass costs 4.50"), 1u) << lines.All();

        // Redrawing a run replaces it where it is; the newest record is another one.
        resort.Apply(Construction::kClose, Construction::ObjectCommand{ resort.Runs[0] });
        resort.Apply(PisteNetwork::kBuildTrail, Wider(*resort.Valley, resort.Runs[0]));
        EXPECT_EQ(lines.Count("redrew run '" + run + "' for "), 1u) << lines.All();
        EXPECT_EQ(lines.Count("built "), 0u) << lines.All();

        // The second is refused only when its turn comes: the first took the object away.
        auto& commands = resort.Valley->GetGameState().Commands;
        for (u32 i = 0; i < 2; ++i)
            ASSERT_TRUE(commands.Submit(*resort.Valley, Construction::kDemolish, Construction::ObjectCommand{ resort.Runs[0] }).Accepted);
        resort.Valley->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(lines.Count("demolished run '" + run + "'"), 1u) << lines.All();
        EXPECT_EQ(lines.Count("did not happen: "), 1u) << lines.All();

        log.Stop();
        const u32 written = lines.Count("");
        resort.Apply(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
        log.Frame(*resort.Valley, 16.0f, true);
        log.Stop();
        EXPECT_EQ(lines.Count(""), written) << "nothing after it is left";
    }

    TEST(KestrelPlayLog, AMinuteOfPlayIsOneLineAndTheMenuIsNoPlay)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");
        for (u32 i = 0; i < 100; ++i)
            log.Frame(*resort.Valley, 1'000.0f, false);
        EXPECT_EQ(lines.Count("minute "), 1u) << "the one at the start:\n"
                                              << lines.All();
        // Every 50th frame takes twice as long: 20.4 ms on average.
        f64 played = 0.0;
        for (u32 i = 0; played < PlayLog::kStatusSeconds; ++i)
        {
            const f32 ms = i % 50 == 0 ? 40.0f : 20.0f;
            log.Frame(*resort.Valley, ms, true);
            played += static_cast<f64>(ms) / 1000.0;
        }
        EXPECT_EQ(lines.Count("minute 1, "), 1u) << lines.All();
        EXPECT_EQ(lines.Count("49 frames a second, 95 % within 20 ms, longest 40 ms"), 1u) << lines.All();
        // A computer that slept for an hour was not played for one.
        log.Frame(*resort.Valley, 3'600'000.0f, true);
        EXPECT_EQ(lines.Count("minute "), 2u) << lines.All();
    }

    TEST(KestrelPlayLog, SumsUpADayWithGuests)
    {
        OpeningResort resort(OfferedWinters(1).at(0));
        PlayLines lines;
        PlayLog log;
        log.Start(*resort.Valley, "a new game");
        resort.AdvanceToFirstOpenDay();
        log.Frame(*resort.Valley, 16.0f, true);
        const std::string date = PlayDate(*resort.Valley).substr(0, 10);
        // Loaded on the first morning: the guests are there, and nobody has ridden yet.
        PlayLog loaded;
        loaded.Start(*resort.Valley, "continues");
        u64 arrived = 0;
        u64 rides = 0;
        for (u64 hour = 9; hour <= 25; ++hour)
        {
            resort.AdvanceToHour(hour);
            log.Frame(*resort.Valley, 16.0f, true);
            if (hour == 10)
            {
                loaded.Frame(*resort.Valley, 16.0f, true);
                EXPECT_EQ(lines.Count("the first ride is over"), 2u) << lines.All();
            }
            const auto* guests = Guests::Find(*resort.Valley);
            ASSERT_NE(guests, nullptr);
            arrived = std::max(arrived, guests->ArrivedToday);
            rides = std::max(rides, guests->RidesToday);
        }
        ASSERT_GT(arrived, 0u);
        ASSERT_GT(rides, 0u);
        EXPECT_EQ(lines.Count("the first guest is here"), 1u) << lines.All();
        EXPECT_EQ(lines.Count("the first ride is over"), 2u) << "one of each log:\n"
                                                             << lines.All();
        EXPECT_EQ(lines.Count(std::format("The day {} had {} guests", date, arrived)), 1u) << lines.All();
        EXPECT_EQ(lines.Count(std::format(" {} rides,", rides)), 1u) << lines.All();
        EXPECT_EQ(lines.Count("went home: "), 1u) << lines.All();

        // The next day. The guests of the day before are no proof of a ride: the lifts may have been
        // closed. That somebody skied a run then is.
        auto& guests = Guests::Ensure(*resort.Valley);
        ASSERT_GT(guests.NextSerial, 1u);
        for (const bool skied : { false, true })
        {
            Reputation::Ensure(*resort.Valley).Memory.Runs = skied ? 1u : 0u;
            guests.RidesToday = 0;
            PlayLog later;
            later.Start(*resort.Valley, "continues");
            guests.RidesToday = 1;
            later.Frame(*resort.Valley, 16.0f, true);
            EXPECT_EQ(lines.Count("the first ride is over"), 3u) << (skied ? "one more only without a run" : "it was missing") << '\n'
                                                                 << lines.All();
        }
    }
} // namespace Kestrel::Tests
