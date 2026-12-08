#include "OloEnginePCH.h"

#include "Kestrel/Presentation/SkierAnimation.h"

#include "OloEngine/Animation/AnimationParameter.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace Kestrel
{
    namespace
    {
        f32 FiniteOrZero(f32 value)
        {
            return std::isfinite(value) ? value : 0.0f;
        }
    } // namespace

    SkierAnimationInput SelectSkierAnimation(const SkierPresentationSample& sample)
    {
        SkierAnimationInput output;
        switch (sample.Activity)
        {
            case SkierActivity::Queue:
                break;
            case SkierActivity::RideChair:
                output.Motion = SkierMotion::Chair;
                break;
            case SkierActivity::RideTBar:
                output.Motion = SkierMotion::TBar;
                break;
            case SkierActivity::Fall:
                output.Motion = SkierMotion::Fall;
                break;
            case SkierActivity::GetUp:
                output.Motion = SkierMotion::GetUp;
                break;
            case SkierActivity::Walk:
                output.Motion = SkierMotion::Walk;
                break;
            case SkierActivity::Descend:
            {
                const f32 speed = std::clamp(FiniteOrZero(sample.Speed), 0.0f, 60.0f);
                const f32 pitch = std::clamp(std::abs(FiniteOrZero(sample.Slope)) / 0.4f, 0.0f, 1.0f);
                const f32 turn = std::clamp(FiniteOrZero(sample.TurnRate), -1.0f, 1.0f);
                const f32 speedWeight = std::min(speed / 5.0f, 1.0f);
                output.Steering = std::clamp(turn / 0.19f * speedWeight * (0.85f + 0.15f * pitch), -1.0f, 1.0f);

                const f32 ability = FiniteOrZero(sample.Ability);
                const bool canCarve = sample.CarvingAvailable && ability >= 0.8f &&
                                      speed >= 4.0f && FiniteOrZero(sample.SkiGrip) >= 0.55f;
                if (ability < 0.42f)
                    output.Motion = SkierMotion::Snowplough;
                else
                    output.Motion = canCarve ? SkierMotion::Carve : SkierMotion::Parallel;
                break;
            }
        }
        return output;
    }

    void SetSkierAnimationParameters(OloEngine::AnimationParameterSet& parameters, const SkierAnimationInput& input)
    {
        // Graph initialization can happen after the first proxy update. Seed either
        // parameter if absent, so Scene's default backfill preserves the first pose.
        static const std::string motion = "Motion";
        static const std::string steering = "Steering";
        if (parameters.HasParameter(motion))
            parameters.SetInt(motion, static_cast<i32>(input.Motion));
        else
            parameters.DefineInt(motion, static_cast<i32>(input.Motion));
        if (!parameters.HasParameter(steering))
            parameters.DefineFloat(steering, input.Steering);
        else if (input.Motion == SkierMotion::Snowplough || input.Motion == SkierMotion::Parallel || input.Motion == SkierMotion::Carve)
            parameters.SetFloat(steering, input.Steering);
        // Keep the last edge angle while an outgoing descent pose fades to
        // fall, queue or walking. Zeroing it would snap the source to straight.
    }
} // namespace Kestrel
