// OLO_TEST_LAYER: L6

// Skiers of every ability coming down a real run in KestrelStart.olo's valley (#1748): a gentle and a
// steep stretch, a bend, a junction and the end at the lift. For the owner's judgement, so the test says
// what it filmed and never that it looks right.
//
//     set OLO_RUN_FILM=vulkan                 (or gl)
//     set OLO_RUN_FILM_RUN=steep              (or gentle: the only one beginners may ski)
//     set OLO_RUN_FILM_FROM=close             (or normal, far)
//     set OLO_RUN_FILM_PLACE=bend,good        (without it everything: steep, gentle, bend, junction, end,
//                                              and one skier of each ability from the top to the lift)
//     set OLO_RUN_FILM_LINE=3545,-3059;3495,-3060;3483,-2804;3545,-2805   (another run, top to bottom, metres;
//                                              it has to end in the base area, FirstDescent::kBase)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelRunFilm.*
//
// Windowless, one run from one distance a process. Guests ride up and ski down by the simulation's own
// choices, at the watch speed (#2182), one simulated second a second. The run is drawn as the player draws it
// and fitted by the trail tool. Frames go to the git-ignored
// OloEditor/assets/tests/visual/runfilm/<run>_<from>_<backend>/<place>_NNNN.jpg, twenty a second:
//
//     ffmpeg -framerate 20 -i bend_%04d.jpg -pix_fmt yuv420p bend.mp4
//
// people.csv beside them has everybody near the filmed place in each frame: the three axes and the place of their
// transform, the model's clip and its phase, and how far the two ends of their skis were from the ground as it is drawn.

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Network/KestrelTrailFit.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GuestMotion.h"

#include "OloEngine/Core/Environment.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace Film;

        constexpr f32 kStep = 0.05f;
        constexpr u32 kPlaceFrames = 500;    // 25 s: with one carrier every few seconds several people pass
        constexpr u32 kFollowFrames = 2'600; // 130 s: the slowest skier on the longer run
        constexpr int kSettleFrames = 60;    // after a cut, until the picture has settled
        constexpr u32 kGuests = 160;         // enough for a queue that never ends
        constexpr u64 kFillSeconds = 360;    // up the longer lift and down the longer run
        constexpr f32 kNear = 40.0f;         // metres from the filmed place: who is in people.csv
        constexpr f32 kSkiTip = 0.97f;       // of the model, metres ahead of the boot and behind it
        constexpr f32 kSkiTail = -0.9f;
        constexpr std::array<std::string_view, GuestMotion::kAbilities> kAbilityNames{ "beginner", "intermediate", "good", "expert" };

        struct LiftKind
        {
            std::string_view Type;
            f32 Corridor; // LiftTypes.olocontent, CorridorHalfWidthMetres
        };
        constexpr LiftKind kTBar{ "kestrel.lift.t_bar", 3.0f };
        constexpr LiftKind kRopeTow{ "kestrel.lift.rope_tow", 2.0f };
        constexpr LiftKind kDoubleChair{ "kestrel.lift.double_chair", 3.5f };
        constexpr LiftKind kSingleChair{ "kestrel.lift.single_chair", 3.0f };

        // A run from its lift's top station to the bottom one, as the player clicks it. The first lift that the
        // ground takes is built.
        struct Drawn
        {
            std::string_view Key;
            std::vector<LiftKind> Lifts;
            std::vector<glm::vec2> Points;
            std::vector<u16> Skills;
        };

        const std::array<Drawn, 2>& Runs()
        {
            static const std::array<Drawn, 2> runs{ {
                // Out along the slope, round a wide bend, 130 m down at 29 % and out to the lift. A red run.
                { "steep",
                  { kDoubleChair, kTBar, kSingleChair },
                  { { 3437, -3084 }, { 3503, -3108 }, { 3549, -3100 }, { 3621, -2991 }, { 3621, -2921 }, { 3588, -2822 }, { 3545, -2805 } },
                  { 380, 650, 900 } },
                // The same way round lower down, 21 % at the steepest. A blue run: beginners ski no other.
                { "gentle",
                  { kTBar, kRopeTow },
                  { { 3469, -2972 }, { 3520, -2992 }, { 3568, -3009 }, { 3607, -2918 }, { 3588, -2822 }, { 3545, -2805 } },
                  { 100, 380, 650, 900 } },
            } };
            return runs;
        }

        // Where the camera is: so far from what it films, so high above the horizon.
        struct Distance
        {
            std::string_view Key;
            f32 Metres;
            f32 Degrees; // 0: at eye height, whatever the ground does
        };
        constexpr std::array<Distance, 3> kDistances{ {
            { "close", 12.0f, 0.0f },
            { "normal", 45.0f, 32.0f },
            { "far", 150.0f, 34.0f },
        } };

        std::vector<std::string> Split(const std::string& text, char at)
        {
            std::vector<std::string> parts;
            std::istringstream stream(text);
            for (std::string part; std::getline(stream, part, at);)
                parts.push_back(part);
            return parts;
        }

        // The built run's centre line, absolute metres.
        struct CentreLine
        {
            std::vector<glm::vec3> Points;
            std::vector<f32> Along; // seen from above
            std::vector<f32> Joints;

            void Add(const glm::vec3& point)
            {
                const f32 step = Points.empty() ? 0.0f : glm::distance(glm::vec2(point.x, point.z), glm::vec2(Points.back().x, Points.back().z));
                if (!Points.empty() && step < 0.01f)
                    return; // both segments have the node they meet at
                Along.push_back(Points.empty() ? 0.0f : Along.back() + step);
                Points.push_back(point);
            }
            [[nodiscard]] f32 Length() const
            {
                return Along.back();
            }
            [[nodiscard]] glm::vec3 At(f32 along) const
            {
                along = std::clamp(along, 0.0f, Length());
                const auto next = std::clamp<sizet>(static_cast<sizet>(std::ranges::upper_bound(Along, along) - Along.begin()), 1, Points.size() - 1);
                return glm::mix(Points[next - 1], Points[next], (along - Along[next - 1]) / (Along[next] - Along[next - 1]));
            }
            // The way down there, seen from above, over `reach` metres to either side.
            [[nodiscard]] glm::vec2 Down(f32 along, f32 reach) const
            {
                const glm::vec3 way = At(along + reach) - At(along - reach);
                return glm::normalize(glm::vec2(way.x, way.z));
            }
            [[nodiscard]] f32 Fall(f32 along, f32 reach) const
            {
                const f32 from = std::max(along - reach, 0.0f), to = std::min(along + reach, Length());
                return (At(from).y - At(to).y) / (to - from);
            }
            [[nodiscard]] f32 Bend(f32 along) const
            {
                return std::acos(std::clamp(glm::dot(Down(along - 20.0f, 5.0f), Down(along + 20.0f, 5.0f)), -1.0f, 1.0f));
            }
            // The place in the middle of the run where `value` is largest.
            [[nodiscard]] f32 Most(const std::function<f32(f32)>& value) const
            {
                f32 best = 0.5f * Length();
                for (f32 along = 45.0f; along < Length() - 45.0f; along += 2.0f)
                    best = value(along) > value(best) ? along : best;
                return best;
            }
            // How far down the run a place is, looked for near `last`.
            [[nodiscard]] f32 Nearest(const glm::vec3& place, f32 last, f32 behind, f32 ahead) const
            {
                f32 best = last, least = std::numeric_limits<f32>::max();
                for (f32 along = std::max(last - behind, 0.0f); along <= std::min(last + ahead, Length()); along += 0.25f)
                {
                    const glm::vec3 at = At(along);
                    if (const f32 off = glm::distance(glm::vec2(at.x, at.z), glm::vec2(place.x, place.z)); off < least)
                    {
                        least = off;
                        best = along;
                    }
                }
                return best;
            }
        };

        PisteNetwork::Point Clicked(glm::vec2 at)
        {
            return { static_cast<i32>(std::lround(100.0f * at.x)), static_cast<i32>(std::lround(100.0f * at.y)) };
        }

        // The first of the run's lifts that can stand there, built and open.
        void BuildLift(Scene& scene, const Drawn& run, u64& record)
        {
            const glm::vec2 top = run.Points.front(), bottom = run.Points.back();
            std::string refused;
            for (const LiftKind& kind : run.Lifts)
            {
                const auto line = Shaped(scene, C::Kind::Lift, kind.Type, { bottom, top }, kind.Corridor);
                if (const auto quote = C::QuotePlacement(scene, line); !quote.Verdict.Accepted)
                {
                    refused += std::format("{}: {}\n", kind.Type, quote.Verdict.Reason);
                    continue;
                }
                std::cout << "[RunFilm] " << kind.Type << " " << glm::distance(top, bottom) << " m\n";
                ASSERT_NO_FATAL_FAILURE(OpenLift(scene, line, record));
                return;
            }
            FAIL() << "no lift of " << run.Key << ":\n"
                   << refused;
        }

        // The run as the player's tool makes it of those clicks, built and open.
        void BuildRun(Scene& scene, const Drawn& run, const LiftTool::Built& lift, CentreLine& line)
        {
            PisteNetwork::TrailCommand drawn;
            drawn.Work = ContentRef::FromId("kestrel.work.trail");
            drawn.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
            drawn.Flags = PisteNetwork::kSmoothTrail | PisteNetwork::kChooseRating;
            drawn.From = lift.Top;
            drawn.To = lift.Bottom;
            drawn.Count = static_cast<u32>(run.Points.size());
            for (sizet i = 0; i < run.Points.size(); ++i)
                drawn.Points[i] = Clicked(run.Points[i]);
            std::fill_n(drawn.WidthsCm.begin(), drawn.Count, 1'400u);
            std::ranges::copy(std::string_view("Film run"), drawn.Name.begin());
            const auto fit = PisteNetwork::FitTrail(scene, drawn);
            std::cout << "[RunFilm] " << fit.Quote.Assessed << ", " << fit.Quote.Length << " m, " << fit.Quote.Drop << " m down, " << fit.Quote.Gradient << " % at the steepest, "
                      << fit.Sketch.Count << " points\n";
            ASSERT_TRUE(fit.Quote.Verdict.Accepted) << fit.Quote.Verdict.Reason;
            // Whoever finds no run they may ski at the top goes home, and the film waits for them in vain.
            for (const u16 skill : run.Skills)
                ASSERT_LE(fit.Quote.AssessedRank, static_cast<i64>(Guests::TierOf(skill))) << "nobody of skill " << skill << " may ski a " << fit.Quote.Assessed << " run";
            ASSERT_NO_FATAL_FAILURE(Apply(scene, PisteNetwork::kBuildTrail, fit.Sketch));
            const u64 record = C::Find(scene)->Records.Last().Id;
            const u64 piste = C::Find(scene)->Records.Last().Trail.Piste;
            ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ record }));

            const auto& network = *PisteNetwork::Find(scene);
            for (const u64 segment : network.GetPistes().at(piste).Segments)
            {
                if (!line.Points.empty())
                    line.Joints.push_back(line.Length());
                for (const auto& sample : network.GetCorridors().at(segment).Samples)
                    line.Add(0.01f * glm::vec3(static_cast<f32>(sample.Position.X), static_cast<f32>(sample.Height), static_cast<f32>(sample.Position.Z)));
            }
            ASSERT_GT(line.Length(), 150.0f);
        }

        // Which of the abilities somebody of that skill has, by the skiers' movement set.
        u32 AbilityOf(u32 skill)
        {
            const auto& from = GuestMotion::Active().Sets.at(0).FromSkill;
            return static_cast<u32>(std::max<std::ptrdiff_t>(std::ranges::count_if(from, [skill](u32 least)
                                                                                   { return skill >= least; }),
                                                             1) -
                                    1);
        }

        TEST(KestrelRunFilm, SkiersComeDownARealRun)
        {
            const auto mode = Env::Get("OLO_RUN_FILM");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_RUN_FILM=vulkan or gl to film skiers on a run";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const std::string wanted = Env::Get("OLO_RUN_FILM_RUN").value_or("steep");
            const auto known = std::ranges::find(Runs(), std::string_view(wanted), &Drawn::Key);
            ASSERT_NE(known, Runs().end()) << wanted;
            Drawn run = *known;
            if (const auto other = Env::Get("OLO_RUN_FILM_LINE"); other && !other->empty())
            {
                run.Points.clear();
                for (const std::string& click : Split(*other, ';'))
                {
                    const auto at = Split(click, ',');
                    ASSERT_EQ(at.size(), 2u) << click;
                    run.Points.emplace_back(std::stof(at[0]), std::stof(at[1]));
                    ASSERT_TRUE(std::isfinite(run.Points.back().x) && std::isfinite(run.Points.back().y)) << click;
                }
                ASSERT_TRUE(run.Points.size() >= 2 && run.Points.size() <= C::kMaxShapePoints) << *other;
            }
            // Only a station there is a way home; everybody else is gone after their first ride.
            ASSERT_LE(glm::distance(run.Points.back(), FirstDescent::Metres(FirstDescent::kBase)), 45.0f) << "the run ends outside the base area";
            const std::string from = Env::Get("OLO_RUN_FILM_FROM").value_or("close");
            const auto distance = std::ranges::find(kDistances, std::string_view(from), &Distance::Key);
            ASSERT_NE(distance, kDistances.end()) << from;
            std::vector<std::string> places{ "steep", "gentle", "bend", "junction", "end" };
            for (const u16 skill : run.Skills)
                places.emplace_back(kAbilityNames[AbilityOf(skill)]);
            if (const auto only = Env::Get("OLO_RUN_FILM_PLACE"); only && !only->empty())
            {
                const auto chosen = Split(*only, ',');
                for (const std::string& name : chosen)
                    ASSERT_TRUE(std::ranges::contains(places, name)) << name;
                places = chosen;
            }

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL run film"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            u64 record = 0;
            ASSERT_NO_FATAL_FAILURE(BuildLift(*scene, run, record));
            const auto lift = LiftTool::FindBuilt(*scene, record);
            ASSERT_TRUE(lift);
            CentreLine line;
            ASSERT_NO_FATAL_FAILURE(BuildRun(*scene, run, *lift, line));
            ASSERT_NO_FATAL_FAILURE(FillLift(*scene, *lift, kGuests, run.Skills, kFillSeconds));
            auto& clock = *Clock::Find(*scene);
            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);

            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/runfilm" / std::format("{}_{}_{}", run.Key, distance->Key, *mode);
            std::filesystem::create_directories(directory);
            std::ofstream people(directory / "people.csv");
            ASSERT_TRUE(people);
            people << "place,frame,second,guest,skill,x,y,z,side_x,side_y,side_z,up_x,up_y,up_z,ahead_x,ahead_y,ahead_z,clip,phase,tip_over_ground,boot_over_ground,tail_over_ground\n";

            const auto ground = [&](const glm::vec3& at)
            { return C::ReadDrawnHeight(*scene, *C::Find(*scene), { at.x, at.z }).value_or(at.y); };
            // Looks at `target`, which is by `at`, from below it and a little from the side away from the lift.
            const glm::vec2 cable = 0.5f * (run.Points.front() + run.Points.back());
            const auto view = [&](const glm::vec3& at, glm::vec2 down, const glm::vec3& target)
            {
                const glm::vec2 right(down.y, -down.x);
                const f32 side = glm::dot(right, glm::vec2(at.x, at.z) - cable) < 0.0f ? -1.0f : 1.0f;
                const f32 turned = glm::radians(35.0f), high = glm::radians(distance->Degrees);
                const glm::vec2 way = down * std::cos(turned) + side * right * std::sin(turned);
                glm::vec3 eye = at + distance->Metres * glm::vec3(way.x * std::cos(high), std::sin(high), way.y * std::cos(high));
                eye.y = distance->Degrees > 0.0f ? std::max(eye.y, ground(eye) + 3.0f) : ground(eye) + 1.7f;
                Aim(*scene, camera, eye, target + glm::vec3(0.0f, 0.9f, 0.0f));
            };
            // Everybody on the snow: not who rides.
            const auto eachOnSnow = [&](const auto& visit)
            {
                const auto& riders = GuestCrowd::LiftFrame(*scene)->Riders;
                const auto& guests = *Guests::Find(*scene);
                for (const auto members : GuestCrowd::Members(*scene))
                {
                    for (const InstanceData& member : members)
                    {
                        const u64 id = member.StableID | Lifts::kGuestRiderBit;
                        const auto* guest = member.StableID < GuestCrowd::kAttendantIds ? Guests::FindGuest(guests, id) : nullptr;
                        if (const auto rider = riders.find(id); guest && (rider == riders.end() || rider->second.Grip < 0))
                            visit(member, *guest, scene->RebasedToAbsolute(glm::vec3(member.Transform[3])));
                    }
                }
            };
            const auto update = [&](f32 seconds, const std::function<void()>& aim)
            {
                Show(*scene, seconds);
                aim();
                scene->OnUpdateRuntime(Timestep{ seconds > 0.0f ? seconds : 1.0f / 60.0f });
            };
            // After a cut the world waits until the picture has settled. Resumed without a command: applying one
            // updates the scene, which now renders, outside a frame.
            const auto settle = [&](int frames, const std::function<void()>& aim)
            {
                scene->SetRenderingEnabled(true);
                clock.Pacing.Speed = 0;
                for (int i = 0; i < frames; ++i)
                    ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                         { update(0.0f, aim); }));
                clock.Pacing.Speed = Clock::kWatchSpeed;
                ASSERT_TRUE(Clock::IsWatching(clock));
            };
            const auto film = [&](const std::string& place, u32 frame, const std::function<void()>& aim, const glm::vec3& at)
            {
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     { update(kStep, aim); }));
                const auto pixels = ReadUIComposite();
                ASSERT_FALSE(pixels.empty());
                ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / std::format("{}_{:04}.jpg", place, frame), pixels));
                eachOnSnow([&](const InstanceData& member, const Guests::Guest& guest, const glm::vec3& boot)
                           {
                    if (glm::distance(boot, at) > kNear)
                        return;
                    const glm::vec3 side(member.Transform[0]), up(member.Transform[1]), ahead(member.Transform[2]);
                    const auto over = [&](f32 metres) { const glm::vec3 end = boot + metres * ahead; return end.y - ground(end); };
                    people << std::format("{},{},{:.2f},{},{},{:.3f},{:.3f},{:.3f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{},{:.4f},{:.3f},{:.3f},{:.3f}\n", place, frame,
                                          static_cast<f32>(frame) * kStep, member.StableID, guest.Skill, boot.x, boot.y, boot.z, side.x, side.y, side.z, up.x, up.y, up.z, ahead.x, ahead.y, ahead.z,
                                          member.GetCrowdClipIndex(), member.Custom, over(kSkiTip), over(0.0f), over(kSkiTail)); });
            };

            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);
            bool warm = false;
            for (const std::string& place : places)
            {
                SCOPED_TRACE(place);
                const auto ability = static_cast<u32>(std::ranges::find(kAbilityNames, std::string_view(place)) - kAbilityNames.begin());
                const int wait = warm ? kSettleFrames : kWarmupFrames;
                warm = true;
                if (ability < kAbilityNames.size())
                {
                    // The next of them who sets out at the top.
                    std::optional<u64> followed;
                    glm::vec3 skier(0.0f);
                    scene->SetRenderingEnabled(false);
                    clock.Pacing.Speed = Clock::kWatchSpeed; // paused until the first place is filmed
                    for (int i = 0; i < 6'000 && !followed; ++i)
                    {
                        update(kStep, [] {});
                        eachOnSnow([&](const InstanceData& member, const Guests::Guest& guest, const glm::vec3& boot)
                                   {
                            if (AbilityOf(guest.Skill) != ability || glm::distance(boot, line.At(10.0f)) > 8.0f)
                                return;
                            followed = member.StableID;
                            skier = boot; });
                    }
                    EXPECT_TRUE(followed) << "nobody of that ability came down";
                    if (!followed)
                        continue;
                    f32 along = line.Nearest(skier, 0.0f, 0.0f, 60.0f);
                    f32 smooth = along;
                    bool there = true;
                    const auto aim = [&]
                    {
                        there = false;
                        eachOnSnow([&](const InstanceData& member, const Guests::Guest&, const glm::vec3& boot)
                                   {
                            if (member.StableID != *followed)
                                return;
                            there = true;
                            skier = boot; });
                        along = line.Nearest(skier, along, 5.0f, 15.0f);
                        smooth += (along - smooth) * (1.0f - std::exp(-kStep / 0.4f));
                        const glm::vec3 centre = line.At(smooth);
                        // From the middle of the run, so that the picture does not swing with the turns.
                        view(centre, line.Down(smooth, 12.0f), glm::mix(centre, skier, 0.6f));
                    };
                    ASSERT_NO_FATAL_FAILURE(settle(wait, aim));
                    u32 frames = 0, after = 0;
                    glm::vec3 last = skier;
                    // Down the run and a few seconds into what comes after it: the place in the queue may lie beside
                    // the run's end, so it is over when the skier walks or stands there.
                    for (; frames < kFollowFrames && there && after < 120; ++frames)
                    {
                        ASSERT_NO_FATAL_FAILURE(film(place, frames, aim, skier));
                        after += along > 0.5f * line.Length() && glm::distance(skier, last) < 2.0f * kStep ? 1u : 0u;
                        last = skier;
                    }
                    std::cout << "[RunFilm] " << (directory / place).string() << " frames=" << frames << " guest=" << *followed << " down_to=" << along << " of " << line.Length() << " m\n";
                    EXPECT_GT(along, line.Length() - 20.0f) << "it was filmed to the end of the run";
                    continue;
                }

                // A place by the run.
                f32 along = line.Length();
                if (place == "steep")
                    along = line.Most([&](f32 at)
                                      { return line.Fall(at, 25.0f); });
                else if (place == "gentle")
                    along = line.Most([&](f32 at)
                                      { return -line.Fall(at, 25.0f); });
                else if (place == "bend")
                    along = line.Most([&](f32 at)
                                      { return line.Bend(at); });
                else if (place == "junction")
                {
                    f32 steepest = -1.0f;
                    for (const f32 joint : line.Joints)
                    {
                        if (joint > 30.0f && joint < line.Length() - 30.0f && line.Fall(joint, 10.0f) > steepest)
                        {
                            steepest = line.Fall(joint, 10.0f);
                            along = joint;
                        }
                    }
                    ASSERT_GE(steepest, 0.0f) << "the run has no junction away from its ends";
                }
                // The end is seen from the run, with the station behind it; a bend from where the run goes on.
                const bool end = place == "end";
                const glm::vec3 at = line.At(end ? along - 6.0f : along);
                const glm::vec2 down = end ? -line.Down(along - 12.0f, 6.0f) : line.Down(place == "bend" ? along + 15.0f : along, 8.0f);
                const auto aim = [&]
                { view(at, down, at); };
                ASSERT_NO_FATAL_FAILURE(settle(wait, aim));
                std::map<u32, std::set<u64>> passed;
                for (u32 frame = 0; frame < kPlaceFrames; ++frame)
                {
                    ASSERT_NO_FATAL_FAILURE(film(place, frame, aim, at));
                    eachOnSnow([&](const InstanceData& member, const Guests::Guest& guest, const glm::vec3& boot)
                               {
                        if (glm::distance(boot, at) < 12.0f)
                            passed[AbilityOf(guest.Skill)].insert(member.StableID); });
                }
                std::cout << "[RunFilm] " << (directory / place).string() << " frames=" << kPlaceFrames << " at=" << along << " of " << line.Length() << " m, falls "
                          << 100.0f * line.Fall(along, 25.0f) << " %, passed:";
                sizet all = 0;
                for (const auto& [which, ids] : passed)
                {
                    std::cout << ' ' << kAbilityNames[which] << '=' << ids.size();
                    all += ids.size();
                }
                std::cout << '\n';
                EXPECT_GE(all, 2u) << "somebody has to come by";
            }
            ASSERT_NO_FATAL_FAILURE(CheckLiftModels(*scene, *GuestCrowd::LiftFrame(*scene)));
            EXPECT_GE(GuestCrowd::LookAheadRuns(*scene), 1u) << "the film shows what the watch speed shows";
        }
    } // namespace
} // namespace Kestrel::Tests
