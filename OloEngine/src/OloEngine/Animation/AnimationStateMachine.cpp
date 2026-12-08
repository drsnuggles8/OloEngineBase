#include "OloEnginePCH.h"
#include "OloEngine/Animation/AnimationStateMachine.h"
#include "OloEngine/Core/Log.h"
#include <algorithm>

namespace OloEngine
{
    namespace
    {
        f32 PlaybackDuration(const AnimationState& state, const AnimationParameterSet& params, f32 completedDuration)
        {
            return completedDuration > 0.0f ? completedDuration : state.GetEffectiveDuration(params);
        }

        f32 AdvanceStateTime(const AnimationState& state, const AnimationParameterSet& params,
                             f32 dt, f32& elapsed, f32& completedDuration)
        {
            if (state.Looping || state.Type != AnimationState::MotionType::BlendTree)
                completedDuration = 0.0f;
            const f32 duration = PlaybackDuration(state, params, completedDuration);
            elapsed += dt;
            if (duration > 0.0f && elapsed >= duration)
            {
                if (state.Looping)
                {
                    while (elapsed >= duration)
                        elapsed -= duration;
                }
                else if (state.Type == AnimationState::MotionType::BlendTree)
                {
                    completedDuration = duration;
                }
            }
            return duration;
        }
    } // namespace

    void AnimationStateMachine::AddState(const AnimationState& state)
    {
        m_States[state.Name] = state;
    }

    void AnimationStateMachine::RemoveState(const std::string& stateName)
    {
        m_States.erase(stateName);

        if (m_DefaultState == stateName)
        {
            m_DefaultState.clear();
        }
        if (m_CurrentState == stateName)
        {
            m_CurrentState.clear();
            m_InTransition = false;
        }
        if (m_TransitionTargetState == stateName)
        {
            m_InTransition = false;
            m_TransitionTargetState.clear();
        }

        std::erase_if(m_Transitions, [&stateName](const AnimationTransition& t)
                      { return t.SourceState == stateName || t.DestinationState == stateName; });
    }

    void AnimationStateMachine::SetDefaultState(const std::string& stateName)
    {
        m_DefaultState = stateName;
    }

    void AnimationStateMachine::AddTransition(const AnimationTransition& transition)
    {
        m_Transitions.push_back(transition);
    }

    void AnimationStateMachine::Start(const AnimationParameterSet& /*params*/)
    {
        OLO_PROFILE_FUNCTION();
        m_CurrentState = m_DefaultState;
        m_CurrentStateTime = 0.0f;
        m_InTransition = false;
        m_TransitionBlendFactor = 0.0f;
        m_TransitionElapsed = 0.0f;
        m_TargetStateTime = 0.0f;
        m_CurrentCompletedDuration = 0.0f;
        m_TargetCompletedDuration = 0.0f;
        m_Started = true;
    }

    void AnimationStateMachine::Update(f32 dt, AnimationParameterSet& params,
                                       sizet boneCount, const PoseEvalContext& ctx,
                                       std::vector<BoneTransform>& outBoneTransforms)
    {
        OLO_PROFILE_FUNCTION();

        m_LastRootMotion = {};

        if (m_CurrentState.empty())
        {
            outBoneTransforms.resize(boneCount);
            return;
        }

        // Cache params for GetCurrentStateNormalizedTime
        m_LastParams = params;

        auto* currentState = GetState(m_CurrentState);
        if (!currentState)
        {
            outBoneTransforms.resize(boneCount);
            return;
        }

        // Advance time (Speed is already factored into GetEffectiveDuration).
        // The pre-advance time feeds root-motion extraction below — the wrap
        // subtraction would otherwise silently discard the overshoot the
        // extractor needs to accumulate across the loop boundary (issue #631).
        const f32 currentStartTime = m_CurrentStateTime;
        const f32 currentDuration = AdvanceStateTime(*currentState, params, dt, m_CurrentStateTime, m_CurrentCompletedDuration);

        m_LastRootMotion = currentState->ExtractRootMotion(currentStartTime, dt, currentDuration, params, ctx);

        if (m_InTransition)
        {
            m_TransitionElapsed += dt;
            m_TransitionBlendFactor = (m_TransitionDuration > 0.0f)
                                          ? glm::clamp(m_TransitionElapsed / m_TransitionDuration, 0.0f, 1.0f)
                                          : 1.0f;

            auto* targetState = GetState(m_TransitionTargetState);
            f32 targetDuration = 0.0f;
            if (targetState)
            {
                const f32 targetStartTime = m_TargetStateTime;
                targetDuration = AdvanceStateTime(*targetState, params, dt, m_TargetStateTime, m_TargetCompletedDuration);

                // Blend the source and target root-motion contributions with the
                // transition factor — the same factor the pose blend uses below.
                const Animation::RootMotionDelta targetRootMotion =
                    targetState->ExtractRootMotion(targetStartTime, dt, targetDuration, params, ctx);
                m_LastRootMotion = Animation::RootMotionUtils::Blend(m_LastRootMotion, targetRootMotion, m_TransitionBlendFactor);
            }

            if (m_TransitionBlendFactor >= 1.0f)
            {
                // Transition complete
                m_CurrentState = m_TransitionTargetState;
                m_CurrentStateTime = m_TargetStateTime;
                m_CurrentCompletedDuration = m_TargetCompletedDuration;
                m_InTransition = false;
                m_TransitionBlendFactor = 0.0f;
                m_TransitionElapsed = 0.0f;
                m_TargetStateTime = 0.0f;
                m_TargetCompletedDuration = 0.0f;

                currentState = GetState(m_CurrentState);
                if (currentState)
                {
                    f32 normalizedTime = 0.0f;
                    if (targetDuration > 0.0f)
                    {
                        normalizedTime = m_CurrentStateTime / targetDuration;
                    }
                    currentState->Evaluate(normalizedTime, params, boneCount, ctx, outBoneTransforms);
                }
                else
                {
                    outBoneTransforms.resize(boneCount);
                }

                // Check for new transitions after completing
                CheckTransitions(params, boneCount);
                return;
            }

            // Cross-fade between current and target states. Reuse persistent
            // scratch (see the member declaration comment) instead of locals
            // that would heap-allocate on every ticked frame of the transition.
            std::vector<BoneTransform>& currentTransforms = m_ScratchCurrentTransforms;
            std::vector<BoneTransform>& targetTransforms = m_ScratchTargetTransforms;
            targetTransforms.clear();

            {
                f32 normalizedTime = 0.0f;
                if (currentDuration > 0.0f)
                {
                    normalizedTime = m_CurrentStateTime / currentDuration;
                }
                currentState->Evaluate(normalizedTime, params, boneCount, ctx, currentTransforms);
            }

            if (targetState)
            {
                f32 normalizedTime = 0.0f;
                if (targetDuration > 0.0f)
                {
                    normalizedTime = m_TargetStateTime / targetDuration;
                }
                targetState->Evaluate(normalizedTime, params, boneCount, ctx, targetTransforms);
            }

            // Blend
            BlendTree::BlendBoneTransforms(currentTransforms, targetTransforms, m_TransitionBlendFactor, outBoneTransforms);
            return;
        }

        // Not in transition - evaluate current state
        f32 normalizedTime = 0.0f;
        if (currentDuration > 0.0f)
        {
            normalizedTime = m_CurrentStateTime / currentDuration;
        }
        currentState->Evaluate(normalizedTime, params, boneCount, ctx, outBoneTransforms);

        // Check for transitions
        CheckTransitions(params, boneCount);
    }

    f32 AnimationStateMachine::GetCurrentStateNormalizedTime() const
    {
        OLO_PROFILE_FUNCTION();
        auto* state = GetState(m_CurrentState);
        if (!state)
        {
            return 0.0f;
        }

        if (const f32 duration = PlaybackDuration(*state, m_LastParams, m_CurrentCompletedDuration); duration > 0.0f)
        {
            return m_CurrentStateTime / duration;
        }
        return 0.0f;
    }

    const AnimationState* AnimationStateMachine::GetState(const std::string& name) const
    {
        if (auto it = m_States.find(name); it != m_States.end())
        {
            return &it->second;
        }
        return nullptr;
    }

    AnimationState* AnimationStateMachine::GetMutableState(const std::string& name)
    {
        if (auto it = m_States.find(name); it != m_States.end())
        {
            return &it->second;
        }
        return nullptr;
    }

    void AnimationStateMachine::CheckTransitions(AnimationParameterSet& params, sizet /*boneCount*/)
    {
        OLO_PROFILE_FUNCTION();
        if (m_InTransition)
        {
            return;
        }

        auto* currentState = GetState(m_CurrentState);
        if (!currentState)
        {
            return;
        }

        const f32 currentDuration = PlaybackDuration(*currentState, params, m_CurrentCompletedDuration);
        f32 normalizedTime = (currentDuration > 0.0f) ? m_CurrentStateTime / currentDuration : 0.0f;

        for (auto const& transition : m_Transitions)
        {
            // Check source state match
            if (!transition.SourceState.empty() && transition.SourceState != "*" && transition.SourceState != m_CurrentState)
            {
                continue;
            }

            // Check can transition to self
            if (!transition.CanTransitionToSelf && transition.DestinationState == m_CurrentState)
            {
                continue;
            }

            // Check destination state exists
            if (!GetState(transition.DestinationState))
            {
                continue;
            }

            // Check exit time
            if (transition.HasExitTime && normalizedTime < transition.ExitTime)
            {
                continue;
            }

            // Check conditions
            if (transition.Evaluate(params))
            {
                StartTransition(transition, params);
                return;
            }
        }
    }

    void AnimationStateMachine::StartTransition(const AnimationTransition& transition, AnimationParameterSet& params)
    {
        OLO_PROFILE_FUNCTION();
        m_InTransition = true;
        m_TransitionTargetState = transition.DestinationState;
        m_TransitionDuration = transition.BlendDuration;
        m_TransitionElapsed = 0.0f;
        m_TransitionBlendFactor = 0.0f;
        m_TargetStateTime = 0.0f;
        m_TargetCompletedDuration = 0.0f;

        // Consume any triggers in the conditions
        for (auto const& condition : transition.Conditions)
        {
            if (condition.Op == TransitionCondition::Comparison::TriggerSet)
            {
                params.ConsumeTrigger(condition.ParameterName);
            }
        }
    }
} // namespace OloEngine
