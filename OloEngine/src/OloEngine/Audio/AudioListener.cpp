#include "OloEnginePCH.h"
#include "AudioListener.h"

#include <miniaudio.h>

#include "AudioEngine.h"

namespace OloEngine
{
    void AudioListener::SetConfig(const AudioListenerConfig& config) const
    {
        AudioEngine::SetListenerCone(config.ConeInnerAngle, config.ConeOuterAngle, config.ConeOuterGain);
    }

    void AudioListener::SetPosition(const glm::vec3& position) const
    {
        auto* engine = (ma_engine*)AudioEngine::GetEngine();
        ::ma_engine_listener_set_position(engine, m_ListenerIndex, position.x, position.y, position.z);
    }

    void AudioListener::SetDirection(const glm::vec3& forward) const
    {
        auto* engine = (ma_engine*)AudioEngine::GetEngine();
        ::ma_engine_listener_set_direction(engine, m_ListenerIndex, forward.x, forward.y, forward.z);
    }

    void AudioListener::SetUp(const glm::vec3& up) const
    {
        AudioEngine::SetListenerUp(up);
    }

    void AudioListener::SetVelocity(const glm::vec3& velocity) const
    {
        auto* engine = (ma_engine*)AudioEngine::GetEngine();
        ::ma_engine_listener_set_velocity(engine, m_ListenerIndex, velocity.x, velocity.y, velocity.z);
    }
} // namespace OloEngine
