#include "OloEnginePCH.h"
#include "Components.h"
#include "OloEngine/Audio/SoundGraph/SoundGraphSound.h"
#include "OloEngine/Audio/SoundGraph/SoundGraphSource.h"

#include <choc/containers/choc_Value.h>

// AudioSoundGraphComponent's special members and gameplay parameter helpers. They live here
// so the Components.h header doesn't drag SoundGraphSource.h / miniaudio into every TU that
// touches a component (which is most of the engine). The Sound pointer is only set by
// Scene::InitAudioRuntime once the graph has compiled + instantiated; before that the
// parameter helpers return false so gameplay can detect not-yet-playable graphs.

namespace OloEngine
{
    namespace
    {
        Audio::SoundGraph::SoundGraphSource* GetLiveSource(const AudioSoundGraphComponent& comp)
        {
            if (!comp.Sound)
                return nullptr;
            return comp.Sound->GetSource();
        }
    } // namespace

    AudioSoundGraphComponent::AudioSoundGraphComponent() = default;
    AudioSoundGraphComponent::~AudioSoundGraphComponent() = default;

    AudioSoundGraphComponent::AudioSoundGraphComponent(const AudioSoundGraphComponent& other)
        : SoundGraphHandle(other.SoundGraphHandle),
          VolumeMultiplier(other.VolumeMultiplier),
          PitchMultiplier(other.PitchMultiplier),
          Looping(other.Looping),
          PlayOnAwake(other.PlayOnAwake),
          Sound(nullptr) // Don't share live audio state across copies.
    {
    }

    auto AudioSoundGraphComponent::operator=(const AudioSoundGraphComponent& other) -> AudioSoundGraphComponent&
    {
        if (this != &other)
        {
            SoundGraphHandle = other.SoundGraphHandle;
            VolumeMultiplier = other.VolumeMultiplier;
            PitchMultiplier = other.PitchMultiplier;
            Looping = other.Looping;
            PlayOnAwake = other.PlayOnAwake;
            Sound = nullptr;
        }
        return *this;
    }

    AudioSoundGraphComponent::AudioSoundGraphComponent(AudioSoundGraphComponent&&) noexcept = default;
    auto AudioSoundGraphComponent::operator=(AudioSoundGraphComponent&&) noexcept -> AudioSoundGraphComponent& = default;

    bool AudioSoundGraphComponent::SetParameter(const std::string& name, f32 value) const
    {
        auto* source = GetLiveSource(*this);
        if (!source)
            return false;
        return source->SetParameter(name, choc::value::createFloat32(value));
    }

    bool AudioSoundGraphComponent::SetParameter(const std::string& name, i32 value) const
    {
        auto* source = GetLiveSource(*this);
        if (!source)
            return false;
        return source->SetParameter(name, choc::value::createInt32(value));
    }

    bool AudioSoundGraphComponent::SetParameter(const std::string& name, bool value) const
    {
        auto* source = GetLiveSource(*this);
        if (!source)
            return false;
        return source->SetParameter(name, choc::value::createBool(value));
    }
} // namespace OloEngine
