#include "OloEnginePCH.h"

#include "Kestrel/Network/KestrelTrailFit.h"

#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace Kestrel::PisteNetwork
{
    using namespace OloEngine;

    namespace
    {
        using Construction::Record;
        using LiftHere = TrailSurroundings::Lift;

        // Metres kept free between a piste's edge and a lift beside it, beyond what the check asks for.
        constexpr f64 kBeside = 1.0;
        // Half of the widest piste that may meet a station. The check allows 12 m for one that leaves at
        // a right angle; a curve needs a little of that.
        constexpr f64 kStationHalfWidth = 10.5;
        constexpr i32 kMostTries = 40;
        constexpr i32 kLastBend = 6;
        constexpr f64 kMostSpread = 12.0;
        constexpr f64 kSpreadStep = 4.0;

        glm::dvec2 Left(glm::dvec2 v)
        {
            return { -v.y, v.x };
        }

        f64 DistanceToSegment(glm::dvec2 point, glm::dvec2 a, glm::dvec2 b)
        {
            const glm::dvec2 ab = b - a;
            const f64 square = glm::dot(ab, ab);
            const f64 t = square > 0.0 ? std::clamp(glm::dot(point - a, ab) / square, 0.0, 1.0) : 0.0;
            return glm::length(point - a - t * ab);
        }

        // A point of the line being tried, in metres.
        struct Handle
        {
            glm::dvec2 At{ 0.0 };
            f64 Width = 0.0;
            i32 Source = -1; // the drawn point, or -1 for one the tool added
        };

        // A station an end of the piste joins.
        struct End
        {
            const LiftHere* Lift = nullptr;
            i32 Index = -1; // of Lift among the surroundings
            glm::dvec2 At{ 0.0 };
            // Along the lift's line, away from the lift.
            glm::dvec2 Out{ 0.0 };
            // Metres to the first tower, or 0 without one.
            f64 Tower = 0.0;
        };

        struct Detour
        {
            u64 Key = 0;
            glm::dvec2 At;
        };

        // One attempt's choices.
        struct Choice
        {
            // How each end leaves its station: 0 as drawn, then one bend after the other (Bends).
            std::array<i32, 2> Bend{};
            // On which side of each lift the piste runs, +1 or -1 of Left(up the line).
            std::vector<f64> Side;
            // Lifts the piste keeps beside: every surface lift, and an aerial one once it was in the way.
            std::vector<bool> Beside;
            f64 Spread = 0.0;
            std::vector<Detour> Detours;
        };

        class Fitter
        {
          public:
            Fitter(const Scene& scene, const TrailCommand& drawn, const TrailSurroundings& around, TrailDraft& draft, Record& row, const TrailGround& ground)
                : m_Scene(scene), m_Around(around), m_Draft(draft), m_Row(row), m_Ground(ground)
            {
                for (u32 i = 0; i < drawn.Count; ++i)
                    m_Drawn.push_back({ glm::dvec2(drawn.Points[i].X, drawn.Points[i].Z) / 100.0,
                                        std::clamp(static_cast<f64>(drawn.WidthsCm[i]), static_cast<f64>(kTrailMinimumWidthCm), 20'000.0) / 100.0, static_cast<i32>(i) });
                m_From = EndAt(row.Trail.From);
                m_To = EndAt(row.Trail.To);
            }

            struct Result
            {
                std::vector<Handle> Line;
                TrailQuote Quote;
            };

            Result Run()
            {
                Choice first;
                for (const LiftHere& lift : m_Around.Lifts)
                {
                    first.Side.push_back(PreferredSide(lift));
                    first.Beside.push_back(!lift.Type.Aerial);
                }
                // The drawn side first, then the other side of the lift an end joins.
                std::vector<Choice> tries{ first };
                for (const auto& end : { m_From, m_To })
                {
                    if (!end || (tries.size() > 1 && tries.back().Side[static_cast<sizet>(end->Index)] * first.Side[static_cast<sizet>(end->Index)] < 0.0))
                        continue;
                    Choice other = first;
                    other.Side[static_cast<sizet>(end->Index)] *= -1.0;
                    tries.push_back(std::move(other));
                }
                std::optional<Result> best, refused;
                for (Choice& choice : tries)
                {
                    Result result = Attempt(std::move(choice));
                    if (result.Quote.Problem.Found())
                    {
                        if (!refused)
                            refused = std::move(result);
                        continue;
                    }
                    // A gentler way out of the station is worth the other side.
                    if (!best || result.Quote.AssessedRank < best->Quote.AssessedRank)
                        best = std::move(result);
                    if (!SteepestOnABend(*best))
                        break;
                }
                return best ? std::move(*best) : std::move(*refused);
            }

          private:
            std::optional<End> EndAt(Id join) const
            {
                const auto node = join ? m_Draft.State.GetNodes().find(join) : m_Draft.State.GetNodes().end();
                if (node == m_Draft.State.GetNodes().end() || node->second.Kind != NodeKind::LiftStation)
                    return {};
                const glm::dvec2 at = glm::dvec2(node->second.Position.X, node->second.Position.Z) / 100.0;
                for (sizet i = 0; i < m_Around.Lifts.size(); ++i)
                {
                    const auto& line = m_Around.Lifts[i].Line;
                    if (m_Around.Lifts[i].Row->Id != node->second.ConstructionObject)
                        continue;
                    End end{ &m_Around.Lifts[i], static_cast<i32>(i), at, line.Direction(), 0.0 };
                    const bool top = glm::length(at - line.Top) < glm::length(at - line.Bottom);
                    if (!top)
                        end.Out = -end.Out;
                    if (const i32 supports = line.Supports.Num(); supports > 2)
                        end.Tower = top ? line.Horizontal - line.Supports[supports - 2].Distance : line.Supports[1].Distance;
                    return end;
                }
                return {};
            }

            static f64 Band(const LiftHere& lift)
            {
                return LiftLine::SweptHalfWidth(lift.Type, lift.Row->Shape.HalfWidth);
            }

            // How far from a lift's line the middle of a piste of this width runs beside it.
            static f64 Keep(const LiftHere& lift, f64 width)
            {
                return Band(lift) + 0.5 * width + kBeside;
            }

            static f64 StationWidth(const End& end, f64 width)
            {
                const f64 most = 2.0 * std::min(kStationHalfWidth, end.Tower > 0.0 ? end.Tower - 0.5 : kStationHalfWidth);
                return std::max(std::min(width, most), kTrailMinimumWidthCm / 100.0);
            }

            // Where the drawn points lie, else to the right going down.
            f64 PreferredSide(const LiftHere& lift) const
            {
                f64 sum = 0.0;
                for (const Handle& handle : m_Drawn)
                {
                    const glm::dvec2 offset = handle.At - lift.Line.Bottom;
                    const f64 along = glm::dot(offset, lift.Line.Direction());
                    if (along > -50.0 && along < lift.Line.Horizontal + 50.0)
                        sum += std::clamp(glm::dot(offset, Left(lift.Line.Direction())), -40.0, 40.0);
                }
                return sum >= 0.0 ? 1.0 : -1.0;
            }

            // The points between a joined station and the drawn line, from the station on. The first bend
            // leaves the lift at a right angle; the later ones go farther out, or round behind
            // the station, or round the head of a piste that already leaves on this side.
            static std::vector<glm::dvec2> Bends(const End& end, i32 bend, f64 side, f64 width)
            {
                const f64 keep = Keep(*end.Lift, width);
                const glm::dvec2 beside = Left(end.Lift->Line.Direction()) * side;
                const auto at = [&](f64 out, f64 aside)
                { return end.At + end.Out * out + beside * aside; };
                switch (bend)
                {
                    case 1:
                        return { at(1.0, keep) };
                    case 2:
                        return { at(0.6 * keep, keep) };
                    case 3:
                        return { at(1.0, 1.5 * keep) };
                    case 4:
                        return { at(1.2 * keep, 1.1 * keep) };
                    case 5:
                        return { at(0.9 * keep, 0.45 * keep), at(0.0, 1.25 * keep) };
                    case 6:
                        return { at(1.7 * keep, keep), at(1.1 * keep, 2.9 * keep) };
                    default:
                        return {};
                }
            }

            f64 SideOf(const Choice& choice, const End& end) const
            {
                return choice.Side[static_cast<sizet>(end.Index)];
            }

            std::vector<Handle> Build(const Choice& choice) const
            {
                std::vector<Handle> drawn = m_Drawn;
                if (m_From)
                    drawn.front().Width = StationWidth(*m_From, drawn.front().Width);
                if (m_To)
                    drawn.back().Width = StationWidth(*m_To, drawn.back().Width);
                std::vector<Handle> body(drawn.begin() + (m_Row.Trail.From ? 1 : 0), drawn.end() - (m_Row.Trail.To ? 1 : 0));

                for (sizet i = 0; i < m_Around.Lifts.size(); ++i)
                {
                    if (!choice.Beside[i])
                        continue;
                    const LiftHere& lift = m_Around.Lifts[i];
                    const glm::dvec2 along = lift.Line.Direction(), across = Left(along);
                    for (Handle& handle : body)
                    {
                        const glm::dvec2 offset = handle.At - lift.Line.Bottom;
                        const f64 keep = Keep(lift, handle.Width) + choice.Spread, place = glm::dot(offset, along), aside = glm::dot(offset, across);
                        if (place > -keep && place < lift.Line.Horizontal + keep && std::abs(aside) < keep)
                            handle.At += across * (choice.Side[i] * keep - aside);
                    }
                }

                std::vector<Handle> head, tail;
                if (m_Row.Trail.From)
                    head.push_back(drawn.front());
                if (m_From)
                {
                    for (const glm::dvec2 at : Bends(*m_From, choice.Bend[0], SideOf(choice, *m_From), drawn.front().Width))
                        head.push_back({ at, drawn.front().Width, -1 });
                }
                if (m_To)
                {
                    for (const glm::dvec2 at : Bends(*m_To, choice.Bend[1], SideOf(choice, *m_To), drawn.back().Width))
                        tail.insert(tail.begin(), { at, drawn.back().Width, -1 });
                }
                if (m_Row.Trail.To)
                    tail.push_back(drawn.back());

                // A point drawn as close to a station as the bend itself only said which way to go.
                const auto taken = [](const Handle& handle, const End& end, f64 width, glm::dvec2 bend)
                {
                    const f64 keep = Keep(*end.Lift, width);
                    return glm::length(handle.At - end.At) < 1.6 * keep || glm::length(handle.At - bend) < 0.8 * keep;
                };
                if (m_From && head.size() > 1)
                {
                    while (!body.empty() && taken(body.front(), *m_From, head.front().Width, head.back().At))
                        body.erase(body.begin());
                }
                if (m_To && tail.size() > 1)
                {
                    while (!body.empty() && taken(body.back(), *m_To, tail.back().Width, tail.front().At))
                        body.pop_back();
                }

                std::vector<Handle> line = std::move(head);
                const auto append = [&](const Handle& handle, bool joined)
                {
                    if (!line.empty() && glm::length(handle.At - line.back().At) < std::max(3.0, 0.25 * handle.Width))
                    {
                        // The joined end stays; what lies on top of it goes.
                        if (!joined || line.size() < 2)
                            return;
                        line.pop_back();
                    }
                    line.push_back(handle);
                };
                for (const Handle& handle : body)
                    append(handle, false);
                for (sizet i = 0; i < tail.size(); ++i)
                    append(tail[i], m_Row.Trail.To && i + 1 == tail.size());

                for (const Detour& detour : choice.Detours)
                    Insert(line, detour.At);
                return line;
            }

            // A point beside an obstacle: a point already there moves, else the nearest section gets one more.
            void Insert(std::vector<Handle>& line, glm::dvec2 at) const
            {
                if (line.size() < 2)
                    return;
                const sizet first = m_Row.Trail.From ? 1 : 0, end = line.size() - (m_Row.Trail.To ? 1 : 0);
                for (sizet i = first; i < end; ++i)
                {
                    if (glm::length(line[i].At - at) < 0.6 * line[i].Width + 4.0)
                    {
                        line[i].At = at;
                        return;
                    }
                }
                sizet best = 0;
                f64 nearest = std::numeric_limits<f64>::max();
                for (sizet i = 0; i + 1 < line.size(); ++i)
                {
                    if (const f64 distance = DistanceToSegment(at, line[i].At, line[i + 1].At); distance < nearest)
                    {
                        nearest = distance;
                        best = i;
                    }
                }
                line.insert(line.begin() + static_cast<std::ptrdiff_t>(best) + 1, { at, 0.5 * (line[best].Width + line[best + 1].Width), -1 });
            }

            // The checks themselves, on the draft network, which is as it was afterwards.
            TrailQuote Check(const std::vector<Handle>& line)
            {
                TrailQuote quote;
                if (line.size() < 2)
                {
                    quote.Problem.What = TrailProblem::Kind::Other;
                    quote.Problem.Text = "A piste needs a start and an end. Click farther down the mountain.";
                    return quote;
                }
                if (line.size() > Construction::kMaxShapePoints)
                {
                    quote.Problem.What = TrailProblem::Kind::Other;
                    quote.Problem.Text = "This is as much as one piste can hold. End it here and start the next one from its end.";
                    return quote;
                }
                Place(m_Row, line);
                quote.Problem = m_Draft.Lay(m_Scene, m_Row, m_Around, m_Ground, quote, false);
                m_Draft.TakeBack(m_Scene, m_Row);
                m_Row.Trail.Piste = m_Piste;
                return quote;
            }

            Result Attempt(Choice choice)
            {
                Result result;
                std::map<u64, i32> asked; // detours tried round one obstacle
                for (i32 tries = 0; tries < kMostTries; ++tries)
                {
                    result.Line = Build(choice);
                    result.Quote = Check(result.Line);
                    if (!result.Quote.Problem.Found() || !Repair(result, choice, asked))
                        break;
                }
                return result;
            }

            // Changes one thing about the choice that may solve the problem. False when nothing is left to try.
            bool Repair(const Result& result, Choice& choice, std::map<u64, i32>& asked) const
            {
                const TrailProblem& problem = result.Quote.Problem;
                const auto sections = static_cast<i32>(result.Line.size()) - 1;
                if (problem.What == TrailProblem::Kind::Other || problem.What == TrailProblem::Kind::Rating || problem.What == TrailProblem::Kind::None || !problem.At)
                    return false;
                const bool lift = problem.What == TrailProblem::Kind::Lift;
                const auto index = lift ? IndexOf(problem.Object) : -1;
                const auto its = [&](const std::optional<End>& end)
                { return end && (!lift || end->Index == index); };
                // A section drawn straight into a station bends there first.
                if (its(m_From) && problem.Section == 1 && choice.Bend[0] == 0)
                {
                    choice.Bend[0] = 1;
                    return true;
                }
                if (its(m_To) && problem.Section == sections && choice.Bend[1] == 0)
                {
                    choice.Bend[1] = 1;
                    return true;
                }
                if (lift && index >= 0 && !choice.Beside[static_cast<sizet>(index)])
                {
                    choice.Beside[static_cast<sizet>(index)] = true;
                    return true;
                }
                const f64 toFrom = m_From ? glm::length(*problem.At - m_From->At) : std::numeric_limits<f64>::max();
                const f64 toTo = m_To ? glm::length(*problem.At - m_To->At) : std::numeric_limits<f64>::max();
                if (const auto& end = toFrom <= toTo ? m_From : m_To; end)
                {
                    const LiftHere& passed = lift && index >= 0 ? m_Around.Lifts[static_cast<sizet>(index)] : *end->Lift;
                    const f64 distance = std::min(toFrom, toTo), reach = 3.0 * Keep(passed, m_Drawn.front().Width);
                    i32& bend = choice.Bend[toFrom <= toTo ? 0 : 1];
                    // Beside a piste that leaves the same way only the widest bend, round its head, helps.
                    if (problem.What == TrailProblem::Kind::Piste && distance < 2.0 * reach && bend < kLastBend)
                    {
                        bend = kLastBend;
                        return true;
                    }
                    if (distance < reach && bend < kLastBend)
                    {
                        ++bend;
                        return true;
                    }
                }
                if (lift && choice.Spread < kMostSpread)
                {
                    choice.Spread += kSpreadStep;
                    return true;
                }
                const bool tower = lift && problem.Conflict.What == LiftLine::TrailConflict::Kind::Tower;
                if ((tower || problem.What == TrailProblem::Kind::Building) && problem.Section > 0)
                    return Detouring(result, choice, asked, problem);
                return false;
            }

            // Round a tower or a building, on the side the line already passes it, then on the other.
            bool Detouring(const Result& result, Choice& choice, std::map<u64, i32>& asked, const TrailProblem& problem) const
            {
                constexpr i32 kMostDetours = 4;
                const glm::dvec2 at = *problem.At;
                const auto key = (static_cast<u64>(static_cast<u32>(static_cast<i32>(std::lround(at.x)))) << 32) | static_cast<u32>(static_cast<i32>(std::lround(at.y)));
                i32& tried = asked[key];
                if (tried > 1 || (tried == 0 && static_cast<i32>(choice.Detours.size()) >= kMostDetours))
                    return false;
                f64 radius = 0.0;
                if (problem.What == TrailProblem::Kind::Building)
                {
                    const auto building = std::ranges::find(m_Around.Buildings, problem.Object, [](const Record* record)
                                                            { return record->Id; });
                    if (building != m_Around.Buildings.end())
                        radius = 0.5 * glm::length(glm::dvec2((*building)->Size.x, (*building)->Size.z));
                }
                const Handle &from = result.Line[static_cast<sizet>(problem.Section) - 1], &to = result.Line[static_cast<sizet>(problem.Section)];
                const glm::dvec2 chord = to.At - from.At;
                const glm::dvec2 across = Left(chord / std::max(glm::length(chord), 1.0e-6));
                // The widest of the piste counts for a building: its land is reserved at one width.
                f64 width = std::max(from.Width, to.Width);
                if (problem.What == TrailProblem::Kind::Building)
                {
                    for (const Handle& handle : result.Line)
                        width = std::max(width, handle.Width);
                }
                f64 side = glm::dot(from.At - at, across) >= 0.0 ? 1.0 : -1.0;
                const auto existing = std::ranges::find(choice.Detours, key, &Detour::Key);
                if (tried == 1)
                {
                    if (existing != choice.Detours.end())
                        side = glm::dot(existing->At - at, across) >= 0.0 ? -1.0 : 1.0;
                    else
                        side = -side;
                }
                const glm::dvec2 detourAt = at + across * (side * (radius + 0.5 * width + 2.0));
                ++tried;
                if (existing != choice.Detours.end())
                    existing->At = detourAt;
                else
                    choice.Detours.push_back({ key, detourAt });
                return true;
            }

            i32 IndexOf(u64 lift) const
            {
                for (sizet i = 0; i < m_Around.Lifts.size(); ++i)
                {
                    if (m_Around.Lifts[i].Row->Id == lift)
                        return static_cast<i32>(i);
                }
                return -1;
            }

            // Whether the steepest stretch is one of the tool's own bends and not what the player drew.
            static bool SteepestOnABend(const Result& result)
            {
                const auto section = static_cast<sizet>(result.Quote.SteepestSection);
                return section > 0 && section < result.Line.size() && (result.Line[section - 1].Source < 0 || result.Line[section].Source < 0);
            }

          public:
            static void Place(Record& row, const std::vector<Handle>& line)
            {
                row.Shape.Points.Reset();
                row.Shape.HalfWidth = 0.0f;
                row.Trail.WidthsCm.Reset();
                for (const Handle& handle : line)
                {
                    // Centimetres, as the command carries them.
                    const auto x = std::lround(handle.At.x * 100.0), z = std::lround(handle.At.y * 100.0);
                    const auto width = static_cast<u32>(std::lround(handle.Width * 100.0));
                    row.Shape.Points.Add({ static_cast<f32>(static_cast<f64>(x) / 100.0), static_cast<f32>(static_cast<f64>(z) / 100.0) });
                    row.Shape.HalfWidth = std::max(row.Shape.HalfWidth, static_cast<f32>(width) / 200.0f);
                    row.Trail.WidthsCm.Add(width);
                }
            }

            void SetPiste(Id piste)
            {
                m_Piste = piste;
            }

          private:
            const Scene& m_Scene;
            const TrailSurroundings& m_Around;
            TrailDraft& m_Draft;
            Record& m_Row;
            const TrailGround& m_Ground;
            std::vector<Handle> m_Drawn;
            std::optional<End> m_From, m_To;
            Id m_Piste = 0;
        };

        // The rating to try with: the hardest of the drawn one's convention when the tool chooses.
        ContentRef HardestOf(const ContentDatabase& content, ContentRef any)
        {
            const auto* rule = content.Find(any);
            if (!rule)
                return any;
            const auto convention = rule->GetString("Convention");
            for (const auto* other : content.GetDefinitions(Content::kPisteRule))
            {
                if (other->GetString("Convention") == convention &&
                    other->GetNumber("MaxGradientPercent").value_or(0.0) > rule->GetNumber("MaxGradientPercent").value_or(0.0))
                    rule = other;
            }
            return ContentRef::FromId(rule->Id.ToView());
        }
    } // namespace

    TrailFit FitTrail(const Scene& scene, const TrailCommand& drawn)
    {
        TrailFit fit;
        fit.Sketch = drawn;
        fit.Sketch.Flags = drawn.Flags & kSmoothTrail;
        fit.PointOf.fill(-1);
        const auto refuse = [&](std::string text)
        {
            fit.Quote.Verdict = GameCommandVerdict::Refuse(text);
            fit.Quote.Problem.What = TrailProblem::Kind::Other;
            fit.Quote.Problem.Text = std::move(text);
            return fit;
        };
        const auto* site = Construction::Find(scene);
        if (!site || drawn.Count < 2 || drawn.Count > Construction::kMaxShapePoints)
            return refuse("A piste needs a start and an end. Click farther down the mountain.");
        const auto around = TrailSurroundings::Read(scene, drawn.Edit);
        if (!around.Refusal.empty())
            return refuse(around.Refusal);

        TrailDraft draft;
        if (const auto* network = Find(scene))
            draft.State = *network;
        Record row;
        row.Id = drawn.Edit ? drawn.Edit : site->NextId;
        row.Kind = Construction::Kind::Trail;
        row.TargetHeight = drawn.Flags & kSmoothTrail ? Construction::kSmoothSections : Construction::kStraightSections;
        if (drawn.Edit)
        {
            const auto old = std::ranges::find(site->Records, drawn.Edit, &Record::Id);
            if (old == site->Records.end() || !old->Present || !old->Trail.Piste)
                return refuse("This piste is gone. Draw a new one.");
            if (const auto removed = draft.Remove(scene, *old, false); !removed.Accepted)
                return refuse(removed.Reason);
            row.Trail.Piste = old->Trail.Piste;
        }
        const ContentRef rating = drawn.Flags & kChooseRating ? HardestOf(*around.Content, drawn.Advertised) : drawn.Advertised;
        const auto* rule = around.Content->Find(rating);
        if (!rule)
            return refuse("This difficulty does not exist here. Choose another one with R.");
        row.Trail.Advertised = rule->Id;
        row.Trail.Name = "-";

        // A piste runs down: a line drawn from the bottom to the top is turned round.
        TrailCommand sketch = drawn;
        const auto height = [&](const Point& point)
        { return Construction::ReadGroundHeight(scene, *site, { static_cast<f32>(point.X / 100.0), static_cast<f32>(point.Z / 100.0) }); };
        const auto top = height(drawn.Points[0]), bottom = height(drawn.Points[drawn.Count - 1]);
        if (top && bottom && *bottom > *top + 1.0f)
        {
            fit.Reversed = true;
            std::reverse(sketch.Points.begin(), sketch.Points.begin() + drawn.Count);
            std::reverse(sketch.WidthsCm.begin(), sketch.WidthsCm.begin() + drawn.Count);
            std::swap(sketch.From, sketch.To);
        }
        row.Trail.From = sketch.From;
        row.Trail.To = sketch.To;

        std::optional<Fitter::Result> result;
        const auto read = Construction::WithGroundHeights(scene, *site, Construction::TerrainRead::Preview,
                                                          [&](const Construction::GroundHeightQuery& heights, const Construction::GroundCellCrossings& cells, const LiftLine::BandCeiling& ceiling)
                                                          {
                                                              const TrailGround ground{ heights, cells, ceiling };
                                                              Fitter fitter(scene, sketch, around, draft, row, ground);
                                                              fitter.SetPiste(row.Trail.Piste);
                                                              result = fitter.Run();
                                                          });
        if (!read.Accepted || !result)
            return refuse(read.Accepted ? std::string("This piste cannot be checked. Draw it again.") : read.Reason);

        // The line that passed, or the last one that did not, as a command.
        Fitter::Place(row, result->Line);
        const i32 count = std::min(row.Shape.Points.Num(), static_cast<i32>(Construction::kMaxShapePoints));
        fit.Sketch.Count = static_cast<u32>(count);
        fit.Sketch.Points = {};
        fit.Sketch.WidthsCm = {};
        fit.Sketch.From = sketch.From;
        fit.Sketch.To = sketch.To;
        for (i32 i = 0; i < count; ++i)
        {
            const auto& handle = result->Line[static_cast<sizet>(i)];
            fit.Sketch.Points[static_cast<sizet>(i)] = { static_cast<i32>(std::lround(handle.At.x * 100.0)), static_cast<i32>(std::lround(handle.At.y * 100.0)) };
            fit.Sketch.WidthsCm[static_cast<sizet>(i)] = row.Trail.WidthsCm[i];
            if (handle.Source >= 0)
                fit.PointOf[static_cast<sizet>(fit.Reversed ? static_cast<i32>(drawn.Count) - 1 - handle.Source : handle.Source)] = i;
        }
        fit.Line = Construction::TraceTrail(row);
        fit.Quote = result->Quote;
        if (fit.Quote.Problem.Found())
        {
            fit.Quote.Verdict = GameCommandVerdict::Refuse(fit.Quote.Problem.Text);
            return fit;
        }
        // The land, the price and the money, by the command's own checks.
        if (drawn.Flags & kChooseRating)
            fit.Sketch.Advertised = ContentRef::FromId(fit.Quote.AssessedId);
        fit.Sketch.TerrainSource = fit.Sketch.ForestSource = 0;
        fit.Quote = Construction::GetTrailPreview(scene, fit.Sketch);
        fit.Sketch.QuotedCost = fit.Quote.Cost;
        fit.Sketch.TerrainSource = fit.Quote.Required.TerrainSource;
        fit.Sketch.ForestSource = fit.Quote.Required.ForestSource;
        if (!fit.Quote.Verdict.Accepted && !fit.Quote.Problem.Found())
        {
            fit.Quote.Problem.What = TrailProblem::Kind::Other;
            fit.Quote.Problem.Text = fit.Quote.Verdict.Reason;
        }
        return fit;
    }
} // namespace Kestrel::PisteNetwork
