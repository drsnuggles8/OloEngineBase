// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "Kestrel/Presentation/SkierAnimation.h"
#include "KestrelTestSupport.h"
#include "OloEngine/Animation/AnimationClip.h"
#include "OloEngine/Animation/AnimationGraphSerializer.h"
#include "OloEngine/Animation/AnimationStateMachine.h"

#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>
#include <array>
#include <limits>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    TEST(SkierAnimation, MapsTheScriptedPathToTheImportedGraphsInputs)
    {
        const auto path = ProjectDirectory() / "Assets/Models/Skier/PreviewSamples.json";
        const auto samples = YAML::LoadFile(path.string())["markers"];
        ASSERT_EQ(samples.size(), 8u);
        for (const auto& row : samples)
        {
            const auto motion = static_cast<SkierMotion>(row["motion"].as<i32>());
            SkierPresentationSample sample{ .Speed = row["speed"].as<f32>(),
                                            .Slope = row["slope"].as<f32>(),
                                            .TurnRate = row["turnRate"].as<f32>(),
                                            .Ability = row["ability"].as<f32>(),
                                            .SkiGrip = row["grip"].as<f32>() };
            switch (motion)
            {
                case SkierMotion::Queue:
                    sample.Activity = SkierActivity::Queue;
                    break;
                case SkierMotion::Chair:
                    sample.Activity = SkierActivity::RideChair;
                    break;
                case SkierMotion::Parallel:
                    sample.Activity = SkierActivity::Descend;
                    break;
                case SkierMotion::Fall:
                    sample.Activity = SkierActivity::Fall;
                    break;
                case SkierMotion::GetUp:
                    sample.Activity = SkierActivity::GetUp;
                    break;
                default:
                    FAIL() << "Unexpected scripted activity";
            }
            const auto animation = SelectSkierAnimation(sample);
            EXPECT_EQ(animation.Motion, motion);
            EXPECT_NEAR(animation.Steering, row["steering"].as<f32>(), 1e-5f);
        }
    }

    TEST(SkierAnimation, DescentRespondsToSignedTurnAndAvailableEquipment)
    {
        SkierPresentationSample sample{ .Activity = SkierActivity::Descend, .Speed = 5.0f, .Slope = 0.18f, .TurnRate = 0.15f, .Ability = 0.9f };
        const auto right = SelectSkierAnimation(sample);
        EXPECT_EQ(right.Motion, SkierMotion::Parallel);
        EXPECT_GT(right.Steering, 0.6f);
        sample.TurnRate *= -1.0f;
        const auto left = SelectSkierAnimation(sample);
        EXPECT_FLOAT_EQ(left.Steering, -right.Steering);
        sample.Speed = 0.0f;
        EXPECT_FLOAT_EQ(SelectSkierAnimation(sample).Steering, 0.0f);
        sample.Speed = 5.0f;
        sample.CarvingAvailable = true;
        EXPECT_EQ(SelectSkierAnimation(sample).Motion, SkierMotion::Carve);
        sample.SkiGrip = 0.25f;
        EXPECT_EQ(SelectSkierAnimation(sample).Motion, SkierMotion::Parallel);
        sample.Ability = 0.25f;
        EXPECT_EQ(SelectSkierAnimation(sample).Motion, SkierMotion::Snowplough);
        sample.TurnRate = std::numeric_limits<f32>::quiet_NaN();
        EXPECT_FLOAT_EQ(SelectSkierAnimation(sample).Steering, 0.0f);
    }

    TEST(SkierAnimation, HoldsOutgoingSteeringDuringAnActivityBlend)
    {
        OloEngine::AnimationParameterSet parameters;
        SetSkierAnimationParameters(parameters, { SkierMotion::Parallel, -.76f });
        SetSkierAnimationParameters(parameters, { SkierMotion::Fall, 0.0f });
        EXPECT_EQ(parameters.GetInt("Motion"), static_cast<i32>(SkierMotion::Fall));
        EXPECT_FLOAT_EQ(parameters.GetFloat("Steering"), -.76f);
        SetSkierAnimationParameters(parameters, { SkierMotion::Snowplough, .42f });
        EXPECT_FLOAT_EQ(parameters.GetFloat("Steering"), .42f);
    }

    TEST(SkierAnimation, AuthoredGraphUsesThePresentationContract)
    {
        using namespace OloEngine;
        const auto path = ProjectDirectory() / "Assets/Models/Skier/Skier.oloanimgraph";
        auto graph = AnimationGraphSerializer::Deserialize(path.string());
        ASSERT_TRUE(graph);
        ASSERT_EQ(graph->Layers.size(), 1u);
        const auto& machine = graph->Layers.front().StateMachine;
        ASSERT_TRUE(machine);

        constexpr std::array names{ "Straight", "Snowplough", "SnowploughLeft", "SnowploughRight",
                                    "ParallelLeft", "ParallelRight", "CarveLeft", "CarveRight",
                                    "Fall", "GetUp", "Queue", "Chair", "TBar", "Walk" };
        std::vector<Ref<AnimationClip>> clips;
        for (const char* name : names)
        {
            auto clip = Ref<AnimationClip>::Create();
            clip->Name = name;
            clip->Duration = 1.0f;
            clips.push_back(MoveTemp(clip));
        }
        graph->ResolveClips(clips);
        ASSERT_FALSE(graph->HasUnresolvedClips());
        graph->Start();
        EXPECT_EQ(graph->GetCurrentStateName(), "Queue");

        struct Case
        {
            SkierPresentationSample Sample;
            const char* State;
        };
        constexpr std::array cases{
            Case{ { .Activity = SkierActivity::RideChair }, "Chair" },
            Case{ { .Activity = SkierActivity::Descend, .Speed = 5.0f, .Ability = 0.25f }, "Snowplough" },
            Case{ { .Activity = SkierActivity::Descend, .Speed = 5.0f, .Ability = 0.7f }, "Parallel" },
            Case{ { .Activity = SkierActivity::Descend, .Speed = 5.0f, .Ability = 0.95f, .CarvingAvailable = true }, "Carve" },
            Case{ { .Activity = SkierActivity::Fall }, "Fall" },
            Case{ { .Activity = SkierActivity::GetUp }, "GetUp" },
            Case{ { .Activity = SkierActivity::Walk }, "Walk" },
            Case{ { .Activity = SkierActivity::Queue }, "Queue" },
            Case{ { .Activity = SkierActivity::RideTBar }, "TBar" }
        };
        for (const auto& test : cases)
        {
            const auto& sample = test.Sample;
            const auto input = SelectSkierAnimation(sample);
            SetSkierAnimationParameters(graph->Parameters, input);
            std::vector<glm::mat4> pose;
            graph->Update(0.01f, 1, pose, { "Root" }, { -1 }, {});
            EXPECT_TRUE(graph->IsInTransition()) << test.State;
            for (int step = 0; step < 6; ++step)
                graph->Update(0.1f, 1, pose, { "Root" }, { -1 }, {});
            EXPECT_EQ(graph->GetCurrentStateName(), test.State);
            EXPECT_FALSE(graph->IsInTransition());
            EXPECT_FALSE(graph->GetLastRootMotion().HasMotion);
        }
    }
} // namespace Kestrel::Tests
