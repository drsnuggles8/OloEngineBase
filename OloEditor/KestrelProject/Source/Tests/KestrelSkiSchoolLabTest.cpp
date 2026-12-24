// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// A day at the ski school lab (issue #1859): the kestrel.cp5.ski-school fixture OloServer
// runs at slice scale (Fixtures/cp5-ski-school-day.json), here at a thousand guests at
// once, with a run without schools as the control. Lesson uptake, the skill of the
// guests on the mountain hour by hour, places, income and wages.

#include "KestrelTestSupport.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        Json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
        }

        // One of the shipped configurations at a twentieth of its visitors and its schools
        // in proportion, stepped as OloServer does.
        Json RunDay(std::string_view id)
        {
            const Json fixture = LoadDocument("cp5-ski-school.json");
            const Json shipped = LoadDocument("cp5-ski-school-day.json").at("configurations");
            Json configuration;
            for (const Json& entry : shipped)
            {
                if (entry.at("id").get<std::string>() == id)
                    configuration = entry;
            }
            if (configuration.is_null())
            {
                ADD_FAILURE() << id << " is not a shipped configuration";
                return {};
            }
            Json& data = configuration["data"];
            data["visitors"] = 1'200u;
            data["groups"] = 4u;
            data["min_peak"] = 1'000u;
            data["schools"] = data.at("schools").get<u32>() > 0 ? 1u : 0u;
            auto scene = PrepareGameFixtureScene(fixture, configuration, 42);
            ResetWaterSystems();
            const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
            Json metrics = Json::object(), invariants = Json::object();
            for (u32 step = 0; step < configuration.at("engine_steps").get<u32>(); ++step)
            {
                scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
                hooks.Observe(*scene, fixture, metrics);
            }
            hooks.Inspect(*scene, fixture, data, metrics, invariants);
            SCOPED_TRACE(metrics.dump());
            for (const char* name : { "ski_school_present", "lesson_gain_bounded", "classes_fit", "lessons_taken", "lesson_income_posted", "instructors_paid",
                                      "guests_conserved", "guest_counts_consistent", "guest_revenue_posted", "guest_peak_reached", "ledger_balanced" })
                EXPECT_TRUE(invariants.contains(name)) << name;
            for (const auto& [name, result] : invariants.items())
                EXPECT_EQ(result, Json(true)) << id << ": " << name;
            return metrics;
        }

        f64 Skill(const Json& metrics, const char* hour, const char* figure = "mean_skill")
        {
            return metrics.at("skill_by_hour").at(hour).at(figure).get<f64>();
        }
    } // namespace

    TEST(KestrelSkiSchoolLab, LessonsAreTakenAndTheMountainSkisBetterForThem)
    {
        const Json without = RunDay("school-20k-none");
        const Json with = RunDay("school-20k");
        ASSERT_TRUE(with.contains("ski_school"));
        const Json& school = with.at("ski_school");
        SCOPED_TRACE(school.dump());
        RecordProperty("ski_school", school.dump());
        RecordProperty("skill_by_hour", with.at("skill_by_hour").dump());

        const f64 uptake = school.at("uptake_percent").get<f64>();
        EXPECT_GT(uptake, 5.0);
        EXPECT_LT(uptake, 40.0) << "a lesson is a choice, not a stop on everyone's day";
        EXPECT_GT(school.at("takers_beginner").get<u64>(), school.at("takers_intermediate").get<u64>()) << "those with most to learn come first";
        EXPECT_EQ(school.at("takers_expert").get<u64>(), 0u);
        EXPECT_GT(school.at("promoted").get<u64>(), 0u);
        EXPECT_GT(school.at("pupils_after").at("up_to_red").get<u64>(), school.at("pupils_before").at("up_to_red").get<u64>());
        EXPECT_EQ(school.at("pupils_after").at("up_to_black").get<u64>(), school.at("pupils_before").at("up_to_black").get<u64>())
            << "no lesson makes a master";

        // The first lessons end an hour after the opening; by early afternoon it shows.
        EXPECT_GT(Skill(with, "13:00"), Skill(with, "13:00", "mean_skill_untaught"));
        EXPECT_DOUBLE_EQ(Skill(without, "13:00"), Skill(without, "13:00", "mean_skill_untaught")) << "nothing else changes a guest's skill";
        EXPECT_EQ(without.at("ski_school").at("lessons").get<u64>(), 0u);
        EXPECT_EQ(without.at("ski_school").at("wages_minor").get<i64>(), 0);
    }

    TEST(KestrelSkiSchoolLab, FewerGuestsLearnWhenLessonsAreDearOrInstructorsFew)
    {
        const auto lessons = [](std::string_view id)
        { return RunDay(id).at("ski_school").at("lessons").get<u64>(); };
        const u64 usual = lessons("school-20k");
        EXPECT_LT(lessons("school-20k-dear"), usual);
        const Json few = RunDay("school-20k-one-teacher");
        EXPECT_LT(few.at("ski_school").at("lessons").get<u64>(), usual);
        EXPECT_GT(few.at("ski_school").at("no_place").get<u64>(), 0u) << "and the player is told why";
    }
} // namespace Kestrel::Tests
