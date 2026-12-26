#include "OloEnginePCH.h"

#include "Kestrel/Presentation/GuestMotion.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/Project.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <map>
#include <stdexcept>

namespace Kestrel::GuestMotion
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::array<std::string_view, kClipCount> kClipNames{
            "Straight",
            "Snowplough",
            "SnowploughLeft",
            "SnowploughRight",
            "ParallelLeft",
            "ParallelRight",
            "Queue",
            "Chair",
            "TBar",
            "Fall",
            "Shuffle",
            "Wait",
            "BoardBar",
            "BoardChair",
            "Attendant",
            "WaitCold",
            "WaitTalk",
            "TurnsBeginner",
            "TurnsIntermediate",
            "TurnsGood",
            "TurnsExpert",
            "TurnsBeginnerSteep",
            "TurnsIntermediateSteep",
            "TurnsGoodSteep",
            "TurnsExpertSteep",
            "FallBack",
            "FallForward",
            "JoinGentle",
            "JoinSteep",
            "SetOff",
            "TBarRight",
            "BoardBarRight",
            "RopeTow",
            "BoardRope",
            "FallSlide",
            "FallSpin",
            "FallTumble",
            "FallLoseSki",
            "AtEase",
            "GetOff",
            "GlideOut",
            "Lie",
            "GetUp",
            "RestOnBack",
            "StepBackIn",
            "SideStep",
            "Instruct",
            "AttendantHelp",
            "AttendantBar",
            "OnSled",
            "Sled",
            "Walk",
            "WalkUnderArm",
            "WalkInHand",
            "StandWithSkis",
            "TakeSkis",
            "PutOnSkis",
            "OnFoot",
        };

        [[nodiscard]] nlohmann::json ReadJson(const std::filesystem::path& path)
        {
            std::ifstream input(path);
            if (!input)
                throw std::runtime_error("the file is missing");
            return nlohmann::json::parse(input);
        }

        [[nodiscard]] f32 Positive(const nlohmann::json& value, const char* what)
        {
            const f32 number = value.get<f32>();
            if (!std::isfinite(number) || number <= 0.0f)
                throw std::runtime_error(std::format("{} must be a number above 0", what));
            return number;
        }

        void AddSet(const nlohmann::json& document, Library& library)
        {
            Set set;
            set.Name = document.at("name").get<std::string>();
            set.Share = Positive(document.at("share"), "share");
            set.FromYear = document.at("fromYear").get<i32>();
            set.SteepGrade = Positive(document.at("steepGrade"), "steepGrade");
            std::ranges::copy(kClipNames, set.Clips.begin());
            for (const auto& [use, name] : document.at("clips").items())
            {
                const auto known = std::ranges::find(kClipNames, use);
                if (known == kClipNames.end())
                    throw std::runtime_error(std::format("nothing plays a clip for '{}'", use));
                set.Clips[static_cast<sizet>(known - kClipNames.begin())] = name.get<std::string>();
            }
            for (const auto& [use, name] : document.at("clips").items())
            {
                // What stands in for another is played for itself, or neither its length would be right.
                const auto known = std::ranges::find(kClipNames, name.get<std::string>());
                if (known != kClipNames.end() && set.Clips[static_cast<sizet>(known - kClipNames.begin())] != *known)
                    throw std::runtime_error(std::format("'{}' stands in for '{}', but has another clip itself", *known, use));
            }

            set.FromSkill = document.at("fromSkill").get<std::array<u32, kAbilities>>();
            if (set.FromSkill[0] != 0 || !std::ranges::is_sorted(set.FromSkill))
                throw std::runtime_error("fromSkill must begin at 0 and rise");
            const auto& turns = document.at("turns");
            if (turns.size() != set.Rows.size())
                throw std::runtime_error(std::format("{} rows of turns, not {}", turns.size(), set.Rows.size()));
            for (u32 row = 0; row < set.Rows.size(); ++row)
            {
                const auto pose = static_cast<Clip>(static_cast<u32>(Clip::TurnsBeginner) + row);
                const std::string_view name = kClipNames[static_cast<sizet>(pose)];
                if (turns[row].at("clip").get<std::string>() != name)
                    throw std::runtime_error(std::format("row {} of the turns must be {}", row, name));
                set.Rows[row] = { pose, Positive(turns[row].at("length"), "length"), Positive(turns[row].at("width"), "width"), row % kAbilities, row >= kAbilities };
            }

            set.FirstBody = static_cast<u32>(library.Bodies.size());
            const auto index = static_cast<u32>(library.Sets.size());
            for (const auto& body : document.at("bodies"))
                library.Bodies.push_back({ body.at("name").get<std::string>(), body.at("model").get<std::string>(), index });
            set.Bodies = static_cast<u32>(library.Bodies.size()) - set.FirstBody;
            if (set.Bodies == 0)
                throw std::runtime_error("no bodies");
            // Who works here wears what no guest does: BodyOf never draws from these.
            for (const auto& body : document.value("staff", nlohmann::json::array()))
                library.Bodies.push_back({ body.at("name").get<std::string>(), body.at("model").get<std::string>(), index });
            if (library.Bodies.size() > kMostBodies)
                throw std::runtime_error(std::format("more than {} bodies in all sets", kMostBodies));
            // Who does which work is the first set's to say; later ones need not.
            if (index == 0)
            {
                const auto works = [&](const char* as) -> u32
                {
                    const auto name = document.at(as).get<std::string>();
                    const auto body = std::ranges::find(library.Bodies, name, &Body::Name);
                    if (body == library.Bodies.end())
                        throw std::runtime_error(std::format("the {} '{}' is none of its bodies", as, name));
                    return static_cast<u32>(body - library.Bodies.begin());
                };
                library.LiftAttendant = works("liftAttendant");
                library.Patroller = works("patroller");
                library.SkiInstructor = works("skiInstructor");
            }
            library.Sets.push_back(std::move(set));
        }
    } // namespace

    std::span<const std::string_view> ClipNames()
    {
        return kClipNames;
    }

    Clip Set::PlayedFor(Clip use) const
    {
        const auto own = std::ranges::find(kClipNames, Clips[static_cast<sizet>(use)]);
        return own == kClipNames.end() ? use : static_cast<Clip>(own - kClipNames.begin());
    }

    const Turns& Set::TurnsOf(u32 skill, f32 grade, f32 room) const
    {
        const auto reached = static_cast<u32>(std::ranges::count_if(FromSkill, [skill](u32 from)
                                                                    { return skill >= from; }));
        const Turns& usual = Rows[std::max(reached, 1u) - 1 + (grade >= SteepGrade ? kAbilities : 0)];
        if (usual.Ability < kParallelFrom || usual.Width <= room)
            return usual;
        const Turns* narrowest = &usual;
        for (const Turns& row : Rows)
        {
            if (row.Ability >= kParallelFrom && row.Width < narrowest->Width)
                narrowest = &row;
        }
        return *narrowest;
    }

    std::optional<u32> Library::BodyOf(u64 hash, i32 year) const
    {
        f32 total = 0.0f;
        for (const Set& set : Sets)
            total += set.FromYear <= year ? set.Share : 0.0f;
        if (total <= 0.0f)
            return std::nullopt;
        // The upper bits choose the set and the rest the body, so a set that begins
        // changes nobody's body among those who do not take it up.
        f32 pick = static_cast<f32>(hash >> 40) / static_cast<f32>(1ull << 24) * total;
        const Set* chosen = nullptr;
        for (const Set& set : Sets)
        {
            if (set.FromYear > year)
                continue;
            chosen = &set;
            if (pick < set.Share)
                break;
            pick -= set.Share;
        }
        return chosen->FirstBody + static_cast<u32>(hash % chosen->Bodies);
    }

    std::vector<u32> Library::GuestBodies() const
    {
        std::vector<u32> bodies;
        for (const Set& set : Sets)
        {
            for (u32 body = 0; body < set.Bodies; ++body)
                bodies.push_back(set.FirstBody + body);
        }
        return bodies;
    }

    std::optional<Library> Load(const std::filesystem::path& assets, std::string& reason)
    {
        Library library;
        std::string file(kListPath);
        try
        {
            const auto list = ReadJson(assets / file);
            for (const auto& set : list.at("sets"))
            {
                file = set.get<std::string>();
                AddSet(ReadJson(assets / file), library);
            }
            if (library.Sets.empty())
                throw std::runtime_error("no sets");
        }
        catch (const std::exception& error)
        {
            reason = std::format("{}: {}", file, error.what());
            return std::nullopt;
        }
        return library;
    }

    const Library& Active()
    {
        static const Library s_None;
        if (!Project::GetActive())
            return s_None;
        // By project: the editor can open another one. The entries never move.
        static std::map<std::filesystem::path, Library> s_Libraries;
        const auto assets = Project::GetAssetDirectory();
        const auto known = s_Libraries.find(assets);
        if (known != s_Libraries.end())
            return known->second;
        std::string reason;
        auto library = Load(assets, reason);
        if (!library)
            OLO_CORE_ERROR("[Kestrel] Guests on screen: the movement sets cannot be read, so no guest is drawn. {}", reason);
        return s_Libraries.emplace(assets, library ? std::move(*library) : Library{}).first->second;
    }
} // namespace Kestrel::GuestMotion
