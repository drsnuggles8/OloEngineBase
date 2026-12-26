#include "OloEnginePCH.h"
#include "AmbientBeds.h"

#include <glm/geometric.hpp>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace OloEngine::Audio
{
    namespace
    {
        // A bed starts above kAudible and stops below kInaudible (-60 and -66 dB). The gap
        // keeps a bed at the edge from starting and stopping every frame.
        constexpr f32 kAudible = 1.0e-3f;
        constexpr f32 kInaudible = 0.5e-3f;
        // Direction and pitch follow at one rate, slow enough that a camera cut is a glide.
        constexpr f32 kPlacementSeconds = 0.15f;
        constexpr f32 kMinPitch = 0.25f;
        constexpr f32 kMaxPitch = 4.0f;

        f32 Approach(f32 seconds, f32 timeConstant)
        {
            return 1.0f - std::exp(-seconds / std::max(timeConstant, 1e-3f));
        }

        // Fails, naming the field, on a value that is not a finite number in range.
        bool ReadNumber(const YAML::Node& bed, const char* field, f32 min, f32 max, f32& value, std::string& outError)
        {
            const YAML::Node node = bed[field];
            if (!node)
                return true;
            f32 read = 0.0f;
            if (!node.IsScalar() || !YAML::convert<f32>::decode(node, read) || !std::isfinite(read) || read < min || read > max)
            {
                outError = std::format("{} must be a number from {} to {}", field, min, max);
                return false;
            }
            value = read;
            return true;
        }
    } // namespace

    std::optional<TArray<AmbientBedDefinition>> ParseAmbientBeds(const std::string& yaml, std::string& outError)
    {
        YAML::Node root;
        try
        {
            root = YAML::Load(yaml);
        }
        catch (const YAML::Exception& e)
        {
            outError = e.what();
            return std::nullopt;
        }
        const YAML::Node list = root.IsMap() ? root["Beds"] : YAML::Node{};
        if (!list || !list.IsSequence() || list.size() == 0)
        {
            outError = "no Beds list";
            return std::nullopt;
        }

        TArray<AmbientBedDefinition> beds;
        for (const auto& node : list)
        {
            AmbientBedDefinition bed;
            const auto text = [&node](const char* field) -> std::string
            {
                return node.IsMap() && node[field] && node[field].IsScalar() ? node[field].Scalar() : std::string{};
            };
            bed.Name = text("Name");
            bed.Clip = text("Clip");
            if (bed.Name.IsEmpty() || bed.Clip.IsEmpty())
            {
                outError = std::format("bed {} needs a Name and a Clip", beds.Num());
                return std::nullopt;
            }
            for (const auto& earlier : beds)
            {
                if (earlier.Name == bed.Name)
                {
                    outError = std::format("two beds are named {}", bed.Name.ToView());
                    return std::nullopt;
                }
            }
            std::string problem;
            if (!ReadNumber(node, "GainDb", -60.0f, 0.0f, bed.GainDb, problem) ||
                !ReadNumber(node, "AttackSeconds", 0.0f, 60.0f, bed.AttackSeconds, problem) ||
                !ReadNumber(node, "ReleaseSeconds", 0.0f, 60.0f, bed.ReleaseSeconds, problem) ||
                !ReadNumber(node, "Priority", 0.0f, 1.0f, bed.Priority, problem))
            {
                outError = std::format("{}: {}", bed.Name.ToView(), problem);
                return std::nullopt;
            }
            beds.Add(std::move(bed));
        }
        return beds;
    }

    bool AmbientBeds::Open(TArray<AmbientBedDefinition> definitions, const std::filesystem::path& assetDirectory)
    {
        m_Beds.Empty();
        bool complete = true;
        for (auto& definition : definitions)
        {
            AmbientBed bed;
            bed.Definition = std::move(definition);
            bed.Gain = std::pow(10.0f, bed.Definition.GainDb / 20.0f);

            const std::string path = (assetDirectory / std::filesystem::path(bed.Definition.Clip.ToView())).string();
            bed.Source = Ref<AudioSource>::Create(path.c_str());
            if (bed.Source->IsLoaded())
            {
                AudioSourceConfig config;
                config.VolumeMultiplier = 0.0f;
                config.Looping = true;
                config.PlayOnAwake = false;
                config.Priority = bed.Definition.Priority;
                bed.Source->SetConfig(config);
                bed.Source->SetListenerRelative({ 0.0f, 0.0f, -1.0f }, 0.0f);
            }
            else
            {
                OLO_CORE_ERROR("[AmbientBeds] {} is silent: its clip {} did not load", bed.Definition.Name.ToView(), path);
                bed.Source = nullptr;
                complete = false;
            }
            m_Beds.Add(std::move(bed));
        }
        return complete;
    }

    i32 AmbientBeds::Find(const std::string_view name) const
    {
        const i32 count = m_Beds.Num();
        for (i32 i = 0; i < count; ++i)
        {
            if (m_Beds[i].Definition.Name.ToView() == name)
                return i;
        }
        return -1;
    }

    void AmbientBeds::SetTarget(const i32 bed, const BedMix& mix, const f32 pitch)
    {
        if (bed < 0 || bed >= m_Beds.Num())
            return;
        auto& state = m_Beds[bed].Current;
        state.Target.Level = std::isfinite(mix.Level) ? std::clamp(mix.Level, 0.0f, 1.0f) : 0.0f;
        const f32 length = glm::length(mix.Direction);
        if (std::isfinite(length) && length > 1e-4f && std::isfinite(mix.Focus))
        {
            state.Target.Direction = mix.Direction / length;
            state.Target.Focus = std::clamp(mix.Focus, 0.0f, 1.0f);
        }
        if (std::isfinite(pitch))
            state.TargetPitch = std::clamp(pitch, kMinPitch, kMaxPitch);
    }

    void AmbientBeds::Update(const f32 seconds)
    {
        if (!std::isfinite(seconds) || seconds < 0.0f)
            return;
        const f32 placement = Approach(seconds, kPlacementSeconds);
        for (auto& bed : m_Beds)
        {
            auto& state = bed.Current;
            const f32 rate = Approach(seconds, state.Target.Level > state.Now.Level ? bed.Definition.AttackSeconds : bed.Definition.ReleaseSeconds);
            state.Now.Level += (state.Target.Level - state.Now.Level) * rate;

            const bool starts = !state.Playing && bed.Source && state.Now.Level > kAudible;
            if (starts)
            {
                // Nothing was heard yet, so there is nothing to glide from.
                state.Now.Direction = state.Target.Direction;
                state.Now.Focus = state.Target.Focus;
                state.Pitch = state.TargetPitch;
            }
            else
            {
                // The focused vector, not the unit direction: it passes through the middle
                // instead of swinging around the head.
                const glm::vec3 from = state.Now.Direction * state.Now.Focus;
                const glm::vec3 now = from + (state.Target.Direction * state.Target.Focus - from) * placement;
                const f32 focus = glm::length(now);
                if (focus > 1e-4f)
                    state.Now.Direction = now / focus;
                state.Now.Focus = focus;
                state.Pitch += (state.TargetPitch - state.Pitch) * placement;
            }
            if (!bed.Source)
                continue;

            if (state.Playing || starts)
            {
                bed.Source->SetVolume(state.Now.Level * bed.Gain);
                bed.Source->SetPitch(state.Pitch);
                bed.Source->SetListenerRelative(state.Now.Direction, state.Now.Focus);
            }
            if (starts)
            {
                bed.Source->Play();
                state.Playing = true;
            }
            else if (state.Playing && state.Now.Level < kInaudible && state.Target.Level < kInaudible)
            {
                bed.Source->Stop();
                state.Playing = false;
            }
        }
    }

    f32 AmbientBeds::GetGain(const i32 bed) const
    {
        const auto& entry = m_Beds[bed];
        return entry.Current.Playing ? entry.Current.Now.Level * entry.Gain : 0.0f;
    }

    u32 AmbientBeds::PlayingCount() const
    {
        u32 count = 0;
        for (const auto& bed : m_Beds)
            count += bed.Current.Playing ? 1 : 0;
        return count;
    }
} // namespace OloEngine::Audio
