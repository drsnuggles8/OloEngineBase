#pragma once

#include "OloEngine/Audio/Ambience/AmbientField.h"
#include "OloEngine/Audio/AudioSource.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace OloEngine::Audio
{
    /// One looping ambience layer, as authored in a sound bed file.
    struct AmbientBedDefinition
    {
        FString Name;
        /// The looping clip, relative to the asset directory. Mono: placement is the bed's.
        FString Clip;
        /// The clip's gain at level 1. Never above 0, so a bed cannot be louder than its clip.
        f32 GainDb = 0.0f;
        /// How long the level takes to rise or fall to 63 % of the way.
        f32 AttackSeconds = 0.4f;
        f32 ReleaseSeconds = 1.0f;
        /// Voice-budget importance. Below 0.5, the default of every other sound: a full mix
        /// takes slots from the beds first.
        f32 Priority = 0.4f;
    };

    struct AmbientBedState
    {
        BedMix Target;
        BedMix Now;
        f32 TargetPitch = 1.0f;
        f32 Pitch = 1.0f;
        bool Playing = false;
    };

    struct AmbientBed
    {
        AmbientBedDefinition Definition;
        Ref<AudioSource> Source; // null when the clip did not load
        f32 Gain = 1.0f;
        AmbientBedState Current;
    };
} // namespace OloEngine::Audio

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Audio::AmbientBedDefinition>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<FString>;
    };

    template<>
    struct TIsTriviallyRelocatable<Audio::AmbientBed>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<Audio::AmbientBedDefinition> &&
                                      TIsTriviallyRelocatable_V<Ref<AudioSource>> &&
                                      TIsTriviallyRelocatable_V<Audio::AmbientBedState>;
    };
} // namespace OloEngine

namespace OloEngine::Audio
{
    /// Reads `Beds:`, a list of maps with the fields above; Name and Clip are required.
    /// Empty, with the reason in `outError`, when anything in it is wrong.
    [[nodiscard]] std::optional<TArray<AmbientBedDefinition>> ParseAmbientBeds(const std::string& yaml, std::string& outError);

    /// Plays a fixed set of ambience beds around the listener, one voice each (#1756).
    ///
    /// The owner says every frame what each bed should be (SetTarget) and Update moves
    /// there smoothly. Beds never react to each other: there is no ducking and no
    /// compressor, so nothing in the mix can pump. A silent bed holds no voice. The beds
    /// are ordinary AudioSource voices of low priority, which leaves the rest of the budget
    /// to single sounds played beside them.
    ///
    /// Game thread only.
    class AmbientBeds
    {
      public:
        /// Opens every bed's clip. A clip that does not load is reported as an error and
        /// its bed stays silent; the others play. False when any did not load.
        bool Open(TArray<AmbientBedDefinition> definitions, const std::filesystem::path& assetDirectory);

        /// -1 when there is no such bed.
        [[nodiscard]] i32 Find(std::string_view name) const;
        [[nodiscard]] i32 Num() const
        {
            return m_Beds.Num();
        }

        void SetTarget(i32 bed, const BedMix& mix, f32 pitch = 1.0f);
        /// Moves every bed towards its target by `seconds` of real time.
        void Update(f32 seconds);

        [[nodiscard]] const AmbientBedState& GetState(i32 bed) const
        {
            return m_Beds[bed].Current;
        }
        /// The bed's gain now, its authored gain included; 0 while it holds no voice.
        [[nodiscard]] f32 GetGain(i32 bed) const;
        /// Beds that hold a voice.
        [[nodiscard]] u32 PlayingCount() const;

      private:
        TArray<AmbientBed> m_Beds;
    };
} // namespace OloEngine::Audio
