#pragma once
#include "OloEngine/Scene/SceneCamera.h"
#include "OloEngine/Scripting/VisualScript/VisualScriptTypes.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Scene/AnimalScheduler.h"
#include "OloEngine/Groom/GroomCoat.h"
#include "OloEngine/Groom/GroomGuideSimulation.h"
#include "OloEngine/Groom/GroomCoatShadow.h"
#include "OloEngine/Groom/GroomFibreScattering.h"
#include "OloEngine/Groom/GroomLod.h"
#include "OloEngine/Groom/GroomVisibility.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MaterialOverride.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Audio/AudioSource.h"
#include "OloEngine/Audio/AudioListener.h"
#include "OloEngine/Audio/AudioEvents/CommandID.h"
#include "OloEngine/Video/VideoPlayer.h"
#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Animation/AnimationGraphComponent.h"
#include "OloEngine/Animation/IKTargetComponent.h"
#include "OloEngine/Animation/SpringBoneComponent.h"
#include "OloEngine/Animation/Retargeting/RetargetingComponent.h"
#include "OloEngine/Animation/FootIKComponent.h"
#include "OloEngine/Animation/LocomotionComponent.h"
#include "OloEngine/Animation/NoiseAnimationComponent.h"
#include "OloEngine/Animation/MorphTargets/MorphTargetComponents.h"
#include "OloEngine/Physics3D/Physics3DTypes.h"
#include "OloEngine/Renderer/EnvironmentMap.h"
#include "OloEngine/Renderer/TimeOfDaySkyHolder.h"
#include "OloEngine/Renderer/StarNestSky.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/Ocean/OceanFFTField.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Crowd/CrowdAnimationComponent.h"
#include "OloEngine/Particle/ParticleSystem.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainGenerator.h"
#include "OloEngine/Terrain/TerrainChunkManager.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "OloEngine/Terrain/TerrainStreamer.h"
#include "OloEngine/Terrain/VirtualTexture/TerrainVirtualTexture.h"
#include "OloEngine/Terrain/Voxel/VoxelOverride.h"
#include "OloEngine/Terrain/Voxel/MarchingCubes.h"
#include "OloEngine/Terrain/Voxel/VoxelGreedyMeshBuilder.h"
#include "OloEngine/Terrain/Foliage/FoliageLayer.h"
#include "OloEngine/Renderer/LOD.h"
#include "OloEngine/Renderer/SphericalHarmonics.h"
#include "OloEngine/Scene/Streaming/StreamingVolumeComponent.h"
#include "OloEngine/Dialogue/DialogueTypes.h"
#include "OloEngine/Localization/LocalizedTextComponent.h"
#include "OloEngine/AI/AIComponents.h"
#include "OloEngine/Navigation/OffMeshLink.h"
#include "OloEngine/Gameplay/Inventory/InventoryComponents.h"
#include "OloEngine/Gameplay/Quest/QuestComponents.h"
#include "OloEngine/Gameplay/Abilities/AbilityComponents.h"
#include "OloEngine/Gameplay/Progression/ProgressionComponents.h"
#include "OloEngine/Gameplay/PlayerRig/PlayerRigComponents.h"
#include "OloEngine/Gameplay/Combat/CombatComponents.h"
#include "OloEngine/Cinematic/CinematicComponent.h"
#include "OloEngine/Tilemap/TilemapComponent.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <box2d/id.h>

#include <algorithm>
#include <cstring>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/norm.hpp>

#include <memory>
#include <map>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace OloEngine
{
    // Runtime objects two components hold by Ref. Their headers change often and most of the
    // engine and its tests include this file, so they stay out of it (#1574): each component's
    // special members, which need the complete type, are in its own .cpp.
    class FoliageRenderer;
    namespace Audio::SoundGraph
    {
        class SoundGraphSound;
    }

    struct IDComponent
    {
        UUID ID;

        IDComponent() = default;
        IDComponent(const IDComponent&) = default;

        // Manual operator== — UUID's implicit operator u64() causes C2666
        // ambiguity with defaulted ==. Compare via explicit u64 conversion.
        auto operator==(const IDComponent& other) const -> bool
        {
            return static_cast<u64>(ID) == static_cast<u64>(other.ID);
        }
    };

    struct TagComponent
    {
        std::string Tag;

        TagComponent() = default;
        TagComponent(const TagComponent& other) = default;
        explicit TagComponent(std::string tag)
            : Tag(std::move(tag)) {}

        explicit operator std::string&()
        {
            return Tag;
        }
        explicit operator const std::string&() const
        {
            return Tag;
        }

        auto operator==(const TagComponent& other) const -> bool
        {
            return Tag == other.Tag;
        }
    };

    // Cold, editor/prefab-authoring-only override-tracking data (issue #444
    // hot/cold split). Most prefab instances have no per-instance overrides at
    // all, so PrefabComponent heap-allocates this on first mutation instead of
    // carrying three empty std::unordered_sets (~180 bytes) on every instance —
    // "present only on prefab instances that actually have overrides" is then
    // literally true (null == no overrides) rather than just conventionally so.
    struct PrefabOverrideSets
    {
        // Components listed here have been intentionally modified on this instance
        // and will not be updated when the source prefab changes.
        std::unordered_set<std::string> Overridden;

        // Components added to this instance that do not exist in the source prefab.
        std::unordered_set<std::string> Added;

        // Components removed from this instance that exist in the source prefab.
        std::unordered_set<std::string> Removed;

        auto operator==(const PrefabOverrideSets&) const -> bool = default;
    };

    struct PrefabComponent
    {
        UUID m_PrefabID{};
        UUID m_PrefabEntityID{};

        PrefabComponent() = default;
        PrefabComponent(const PrefabComponent& other)
            : m_PrefabID(other.m_PrefabID), m_PrefabEntityID(other.m_PrefabEntityID),
              m_Overrides(other.m_Overrides ? std::make_unique<PrefabOverrideSets>(*other.m_Overrides) : nullptr)
        {
        }
        PrefabComponent(PrefabComponent&&) = default;
        auto operator=(const PrefabComponent& other) -> PrefabComponent&
        {
            if (this != &other)
            {
                m_PrefabID = other.m_PrefabID;
                m_PrefabEntityID = other.m_PrefabEntityID;
                m_Overrides = other.m_Overrides ? std::make_unique<PrefabOverrideSets>(*other.m_Overrides) : nullptr;
            }
            return *this;
        }
        auto operator=(PrefabComponent&&) -> PrefabComponent& = default;
        PrefabComponent(UUID prefabID, UUID prefabEntityID)
            : m_PrefabID(prefabID), m_PrefabEntityID(prefabEntityID) {}

        [[nodiscard]] inline bool IsValid() const noexcept
        {
            return static_cast<u64>(m_PrefabID) != 0 && static_cast<u64>(m_PrefabEntityID) != 0;
        }

        [[nodiscard]] const std::unordered_set<std::string>& GetOverriddenComponents() const noexcept
        {
            static const std::unordered_set<std::string> kEmpty;
            return m_Overrides ? m_Overrides->Overridden : kEmpty;
        }

        [[nodiscard]] const std::unordered_set<std::string>& GetAddedComponents() const noexcept
        {
            static const std::unordered_set<std::string> kEmpty;
            return m_Overrides ? m_Overrides->Added : kEmpty;
        }

        [[nodiscard]] const std::unordered_set<std::string>& GetRemovedComponents() const noexcept
        {
            static const std::unordered_set<std::string> kEmpty;
            return m_Overrides ? m_Overrides->Removed : kEmpty;
        }

        [[nodiscard]] inline bool IsComponentOverridden(const std::string& componentName) const
        {
            return m_Overrides && m_Overrides->Overridden.contains(componentName);
        }

        [[nodiscard]] inline bool IsComponentAdded(const std::string& componentName) const
        {
            return m_Overrides && m_Overrides->Added.contains(componentName);
        }

        [[nodiscard]] inline bool IsComponentRemoved(const std::string& componentName) const
        {
            return m_Overrides && m_Overrides->Removed.contains(componentName);
        }

        [[nodiscard]] inline bool HasAnyOverrides() const noexcept
        {
            return m_Overrides && (!m_Overrides->Overridden.empty() || !m_Overrides->Added.empty() || !m_Overrides->Removed.empty());
        }

        inline void MarkComponentOverridden(const std::string& componentName)
        {
            EnsureOverrides().Overridden.insert(componentName);
        }

        inline void MarkComponentAdded(const std::string& componentName)
        {
            EnsureOverrides().Added.insert(componentName);
        }

        inline void MarkComponentRemoved(const std::string& componentName)
        {
            EnsureOverrides().Removed.insert(componentName);
        }

        inline void SetOverriddenComponents(std::unordered_set<std::string> names)
        {
            EnsureOverrides().Overridden = std::move(names);
        }

        inline void SetAddedComponents(std::unordered_set<std::string> names)
        {
            EnsureOverrides().Added = std::move(names);
        }

        inline void SetRemovedComponents(std::unordered_set<std::string> names)
        {
            EnsureOverrides().Removed = std::move(names);
        }

        inline void ClearComponentOverride(const std::string& componentName)
        {
            if (!m_Overrides)
                return;
            m_Overrides->Overridden.erase(componentName);
            m_Overrides->Added.erase(componentName);
            m_Overrides->Removed.erase(componentName);
        }

        inline void ClearAllOverrides()
        {
            m_Overrides.reset();
        }

        // Manual operator== — UUID members would trigger C2666 ambiguity with
        // defaulted ==. Compare UUIDs via u64; treat a null override blob as
        // equivalent to one with all-empty sets.
        auto operator==(const PrefabComponent& other) const -> bool
        {
            if (static_cast<u64>(m_PrefabID) != static_cast<u64>(other.m_PrefabID) || static_cast<u64>(m_PrefabEntityID) != static_cast<u64>(other.m_PrefabEntityID))
                return false;
            static const PrefabOverrideSets kEmpty;
            const auto& a = m_Overrides ? *m_Overrides : kEmpty;
            const auto& b = other.m_Overrides ? *other.m_Overrides : kEmpty;
            return a == b;
        }

      private:
        std::unique_ptr<PrefabOverrideSets> m_Overrides;

        PrefabOverrideSets& EnsureOverrides()
        {
            if (!m_Overrides)
                m_Overrides = std::make_unique<PrefabOverrideSets>();
            return *m_Overrides;
        }
    };

    // Regression guard for issue #444: before the hot/cold split PrefabComponent
    // carried three inline std::unordered_sets (~184-208 bytes depending on
    // stdlib); it should now be just the two UUIDs plus one pointer.
    static_assert(sizeof(PrefabComponent) <= 32, "PrefabComponent grew back into hot-array bloat — keep override tracking behind PrefabOverrideSets (issue #444)");

    struct TransformComponent
    {
        OLO_PROPERTY()
        glm::vec3 Translation = { 0.0f, 0.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec3 Scale = { 1.0f, 1.0f, 1.0f };

      private:
        // Reflection serializes the human-readable Euler under key "Rotation" (matching the
        // engine's GetRotationEuler() on-disk format); the authoritative quaternion is Skip'd
        // and resynced from Euler in OnDeserialized() below — so reflection round-trips the
        // exact same YAML the hand-written serializer produces.
        OLO_SERIALIZE(Key, "Rotation")
        OLO_PROPERTY(Name = "Rotation", Type = "vec3", Get = "comp.GetRotationEuler()", Set = "comp.SetRotationEuler({v})")
        glm::vec3 RotationEuler = { 0.0f, 0.0f, 0.0f };
        OLO_SERIALIZE(Skip)
        glm::quat Rotation = { 1.0f, 0.0f, 0.0f, 0.0f };

        // Runtime-only cache of the local TRS matrix. NOT serialized and excluded
        // from operator== (see below): purely a perf accelerator for GetTransform().
        // Because Translation/Scale are public and mutated in-place across the code
        // base, a setter-invalidated dirty flag would miss those writes; instead the
        // cache validates itself by bit-comparing the current TRS inputs against the
        // inputs it was built from, so any mutation path invalidates it correctly.
        OLO_SERIALIZE(Skip)
        mutable glm::mat4 m_CachedTransform{ 1.0f };
        OLO_SERIALIZE(Skip)
        mutable glm::vec3 m_CachedTranslation{ 0.0f,
                                               0.0f,
                                               0.0f };
        OLO_SERIALIZE(Skip)
        mutable glm::quat m_CachedRotation{ 1.0f,
                                            0.0f,
                                            0.0f,
                                            0.0f };
        OLO_SERIALIZE(Skip)
        mutable glm::vec3 m_CachedScale{ 1.0f,
                                         1.0f,
                                         1.0f };
        OLO_SERIALIZE(Skip)
        mutable bool m_CacheValid = false;

      public:
        TransformComponent() = default;
        TransformComponent(const TransformComponent& other) = default;
        explicit TransformComponent(const glm::vec3& translation)
            : Translation(translation) {}

        // Post-deserialize hook for the reflection serializer: it writes RotationEuler directly
        // (bypassing SetRotationEuler), so resync the authoritative quaternion from the Euler.
        // Unused by the hand-written engine serializer, which calls SetRotationEuler on load.
        void OnDeserialized()
        {
            Rotation = glm::quat(RotationEuler);
        }

        [[nodiscard("Store this!")]] glm::vec3 GetRotationEuler() const
        {
            return RotationEuler;
        }

        void SetRotationEuler(const glm::vec3& euler)
        {
            RotationEuler = euler;
            Rotation = glm::quat(euler);
        }

        [[nodiscard("Store this!")]] glm::quat GetRotation() const
        {
            return Rotation;
        }

        void SetRotation(const glm::quat& quat)
        {
            if (f32 const len2 = glm::dot(quat, quat); len2 < 1e-12f)
            {
                Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                RotationEuler = glm::vec3(0.0f);
                return;
            }

            auto wrapToPi = [](glm::vec3 v)
            {
                return glm::mod(v + glm::pi<float>(), 2.0f * glm::pi<float>()) - glm::pi<float>();
            };

            auto originalEuler = RotationEuler;
            Rotation = glm::normalize(quat);
            RotationEuler = glm::eulerAngles(Rotation);

            glm::vec3 alternate1 = { RotationEuler.x - glm::pi<float>(), glm::pi<float>() - RotationEuler.y, RotationEuler.z - glm::pi<float>() };
            glm::vec3 alternate2 = { RotationEuler.x + glm::pi<float>(), glm::pi<float>() - RotationEuler.y, RotationEuler.z - glm::pi<float>() };
            glm::vec3 alternate3 = { RotationEuler.x + glm::pi<float>(), glm::pi<float>() - RotationEuler.y, RotationEuler.z + glm::pi<float>() };
            glm::vec3 alternate4 = { RotationEuler.x - glm::pi<float>(), glm::pi<float>() - RotationEuler.y, RotationEuler.z + glm::pi<float>() };

            float distance0 = glm::length2(wrapToPi(RotationEuler - originalEuler));
            float distance1 = glm::length2(wrapToPi(alternate1 - originalEuler));
            float distance2 = glm::length2(wrapToPi(alternate2 - originalEuler));
            float distance3 = glm::length2(wrapToPi(alternate3 - originalEuler));
            float distance4 = glm::length2(wrapToPi(alternate4 - originalEuler));

            float best = distance0;
            if (distance1 < best)
            {
                best = distance1;
                RotationEuler = alternate1;
            }
            if (distance2 < best)
            {
                best = distance2;
                RotationEuler = alternate2;
            }
            if (distance3 < best)
            {
                best = distance3;
                RotationEuler = alternate3;
            }
            if (distance4 < best)
            {
                best = distance4;
                RotationEuler = alternate4;
            }

            // Unwrap each axis to be within ±π of the original Euler to maintain continuity
            auto constexpr twoPi = 2.0f * glm::pi<float>();
            for (int i = 0; i < 3; ++i)
            {
                float diff = RotationEuler[i] - originalEuler[i];
                if (diff > glm::pi<float>())
                    RotationEuler[i] -= twoPi;
                else if (diff < -glm::pi<float>())
                    RotationEuler[i] += twoPi;
                else
                {
                    // No additional handling required.
                }
            }
        }

        void SetTransform(const glm::mat4& transform);

        [[nodiscard("Store this!")]] glm::mat4 GetTransform() const
        {
            // O(1) cache hit when the local TRS inputs are bit-identical to the last
            // build; otherwise rebuild once and remember the inputs. Bit-exact compare
            // is intentional (cpp-coding-quality §2b): identical bits reproduce an
            // identical matrix, and any real edit differs in at least one bit.
            if (m_CacheValid && Math::BitwiseEqual(m_CachedTranslation, Translation) && Math::BitwiseEqual(m_CachedRotation, Rotation) && Math::BitwiseEqual(m_CachedScale, Scale))
            {
                return m_CachedTransform;
            }

            m_CachedTransform = glm::translate(glm::mat4(1.0f), Translation) * glm::toMat4(Rotation) * glm::scale(glm::mat4(1.0f), Scale);
            m_CachedTranslation = Translation;
            m_CachedRotation = Rotation;
            m_CachedScale = Scale;
            m_CacheValid = true;
            return m_CachedTransform;
        }

        // Compares only the fields that actually define the transform: Translation,
        // Scale, and the Rotation quat used by GetTransform(). RotationEuler is a
        // history-dependent display representation (SetRotation() picks among
        // equivalent Euler angles for gizmo continuity), so two identical rotations
        // can hold different Euler values — including it would report false
        // inequality on SetRotation() paths. The runtime-only cache fields are
        // likewise excluded so cache state never affects equality (undo
        // change-detection and round-trip tests rely on this). Bit-exact per §2a/§7.
        auto operator==(const TransformComponent& other) const -> bool
        {
            return Math::BitwiseEqual(Translation, other.Translation) && Math::BitwiseEqual(Scale, other.Scale) && Math::BitwiseEqual(Rotation, other.Rotation);
        }
    };

    struct SpriteRendererComponent
    {
        OLO_PROPERTY()
        glm::vec4 Color{ 1.0f, 1.0f, 1.0f, 1.0f };
        OLO_SERIALIZE(TextureSRGB)
        Ref<Texture2D> Texture = nullptr;
        OLO_PROPERTY()
        f32 TilingFactor = 1.0f;

        SpriteRendererComponent() = default;
        SpriteRendererComponent(const SpriteRendererComponent&) = default;
        explicit SpriteRendererComponent(const glm::vec4& color)
            : Color(color) {}

        auto operator==(const SpriteRendererComponent&) const -> bool = default;
    };

    struct CircleRendererComponent
    {
        OLO_PROPERTY()
        glm::vec4 Color{ 1.0f, 1.0f, 1.0f, 1.0f };
        OLO_PROPERTY()
        f32 Thickness = 1.0f;
        OLO_PROPERTY()
        f32 Fade = 0.005f;

        CircleRendererComponent() = default;
        CircleRendererComponent(const CircleRendererComponent&) = default;

        auto operator==(const CircleRendererComponent&) const -> bool = default;
    };

    struct CameraComponent
    {
        // TODO(olbu): think about moving to Scene
        OLO_PROPERTY(Name = "ProjectionType", Type = "int", Get = "static_cast<int>(comp.Camera.GetProjectionType())", Set = "comp.Camera.SetProjectionType(static_cast<SceneCamera::ProjectionType>({v}))")
        OLO_PROPERTY(Name = "PerspectiveFOV", Type = "float", Get = "comp.Camera.GetPerspectiveVerticalFOV()", Set = "comp.Camera.SetPerspectiveVerticalFOV({v})")
        OLO_PROPERTY(Name = "PerspectiveNearClip", Type = "float", Get = "comp.Camera.GetPerspectiveNearClip()", Set = "comp.Camera.SetPerspectiveNearClip({v})")
        OLO_PROPERTY(Name = "PerspectiveFarClip", Type = "float", Get = "comp.Camera.GetPerspectiveFarClip()", Set = "comp.Camera.SetPerspectiveFarClip({v})")
        OLO_PROPERTY(Name = "OrthographicSize", Type = "float", Get = "comp.Camera.GetOrthographicSize()", Set = "comp.Camera.SetOrthographicSize({v})")
        OLO_PROPERTY(Name = "OrthographicNearClip", Type = "float", Get = "comp.Camera.GetOrthographicNearClip()", Set = "comp.Camera.SetOrthographicNearClip({v})")
        OLO_PROPERTY(Name = "OrthographicFarClip", Type = "float", Get = "comp.Camera.GetOrthographicFarClip()", Set = "comp.Camera.SetOrthographicFarClip({v})")
        SceneCamera Camera;
        OLO_PROPERTY()
        bool Primary = true;
        OLO_PROPERTY()
        bool FixedAspectRatio = false;
        bool RuntimeControl = false;
        f32 FlySpeed = 5.0f;

        CameraComponent() = default;
        CameraComponent(const CameraComponent&) = default;

        // Manual operator== — SceneCamera lacks defaulted ==. Compare the
        // user-visible projection state via getters, which captures every
        // serialized field. Float members go through Math::BitwiseEqual
        // (cpp-coding-quality §2a). Other fields are POD and trivially compared.
        auto operator==(const CameraComponent& other) const -> bool
        {
            if (Camera.GetProjectionType() != other.Camera.GetProjectionType())
                return false;
            if (const auto type = Camera.GetProjectionType(); type == SceneCamera::ProjectionType::Perspective)
            {
                if (!Math::BitwiseEqual(Camera.GetPerspectiveVerticalFOV(), other.Camera.GetPerspectiveVerticalFOV()))
                    return false;
                if (!Math::BitwiseEqual(Camera.GetPerspectiveNearClip(), other.Camera.GetPerspectiveNearClip()))
                    return false;
                if (!Math::BitwiseEqual(Camera.GetPerspectiveFarClip(), other.Camera.GetPerspectiveFarClip()))
                    return false;
            }
            else
            {
                if (!Math::BitwiseEqual(Camera.GetOrthographicSize(), other.Camera.GetOrthographicSize()))
                    return false;
                if (!Math::BitwiseEqual(Camera.GetOrthographicNearClip(), other.Camera.GetOrthographicNearClip()))
                    return false;
                if (!Math::BitwiseEqual(Camera.GetOrthographicFarClip(), other.Camera.GetOrthographicFarClip()))
                    return false;
            }
            return Primary == other.Primary && FixedAspectRatio == other.FixedAspectRatio && RuntimeControl == other.RuntimeControl && Math::BitwiseEqual(FlySpeed, other.FlySpeed);
        }
    };

    // Physics

    struct Rigidbody2DComponent
    {
        enum class BodyType
        {
            Static = 0,
            Dynamic,
            Kinematic
        };
        // Key parity with the engine's on-disk "BodyType". NOTE: the hand-written engine serializer
        // writes this enum as a STRING (RigidBody2DBodyTypeToString) while reflection writes it as an
        // int — the engine is inconsistent (Rigidbody3D's BodyType is int); reflection is uniform.
        OLO_SERIALIZE(Key, "BodyType")
        OLO_PROPERTY(Name = "Type", Type = "int", Get = "static_cast<int>(comp.Type)", Set = "comp.Type = static_cast<Rigidbody2DComponent::BodyType>({v})")
        BodyType Type = BodyType::Static;
        OLO_PROPERTY()
        bool FixedRotation = false;

        // Persisted velocity — snapshot from runtime before save, applied on body creation
        OLO_PROPERTY()
        glm::vec2 LinearVelocity = { 0.0f, 0.0f };
        OLO_PROPERTY()
        f32 AngularVelocity = 0.0f;

        // Storage for runtime
        OLO_SERIALIZE(Skip)
        b2BodyId RuntimeBody = b2_nullBodyId;

        Rigidbody2DComponent() = default;
        Rigidbody2DComponent(const Rigidbody2DComponent&) = default;

        // Compare only authored fields. RuntimeBody is a b2BodyId set by the
        // physics system when entering Play mode; including it in equality
        // would flag enter/exit-play as an authored change. Float fields use
        // Math::BitwiseEqual per cpp-coding-quality §2a.
        auto operator==(const Rigidbody2DComponent& other) const -> bool
        {
            return Type == other.Type && FixedRotation == other.FixedRotation && Math::BitwiseEqual(LinearVelocity, other.LinearVelocity) && Math::BitwiseEqual(AngularVelocity, other.AngularVelocity);
        }
    };

    struct BoxCollider2DComponent
    {
        OLO_PROPERTY()
        glm::vec2 Offset = { 0.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec2 Size = { 0.5f, 0.5f };

        // TODO(olbu): move into physics material in the future maybe
        OLO_PROPERTY()
        f32 Density = 1.0f;
        OLO_PROPERTY()
        f32 Friction = 0.5f;
        OLO_PROPERTY()
        f32 Restitution = 0.0f;
        f32 RestitutionThreshold = 0.5f;

        // Storage for runtime
        OLO_SERIALIZE(Skip)
        void* RuntimeFixture = nullptr;

        BoxCollider2DComponent() = default;
        BoxCollider2DComponent(const BoxCollider2DComponent&) = default;

        // RuntimeFixture (void*) is a Box2D handle populated on Play; excluded
        // from equality so play-mode enter/exit doesn't show as authored change.
        auto operator==(const BoxCollider2DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(Offset, other.Offset) && Math::BitwiseEqual(Size, other.Size) && Math::BitwiseEqual(Density, other.Density) && Math::BitwiseEqual(Friction, other.Friction) && Math::BitwiseEqual(Restitution, other.Restitution) && Math::BitwiseEqual(RestitutionThreshold, other.RestitutionThreshold);
        }
    };

    struct CircleCollider2DComponent
    {
        OLO_PROPERTY()
        glm::vec2 Offset = { 0.0f, 0.0f };
        OLO_PROPERTY()
        f32 Radius = 0.5f;

        // TODO(olbu): move into physics material in the future maybe
        OLO_PROPERTY()
        f32 Density = 1.0f;
        OLO_PROPERTY()
        f32 Friction = 0.5f;
        OLO_PROPERTY()
        f32 Restitution = 0.0f;
        f32 RestitutionThreshold = 0.5f;

        // Storage for runtime
        OLO_SERIALIZE(Skip)
        void* RuntimeFixture = nullptr;

        CircleCollider2DComponent() = default;
        CircleCollider2DComponent(const CircleCollider2DComponent&) = default;

        // RuntimeFixture (void*) is a Box2D handle populated on Play; excluded.
        auto operator==(const CircleCollider2DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(Offset, other.Offset) && Math::BitwiseEqual(Radius, other.Radius) && Math::BitwiseEqual(Density, other.Density) && Math::BitwiseEqual(Friction, other.Friction) && Math::BitwiseEqual(Restitution, other.Restitution) && Math::BitwiseEqual(RestitutionThreshold, other.RestitutionThreshold);
        }
    };

    // 3D Physics Components

    enum class BodyType3D
    {
        Static = 0,
        Dynamic,
        Kinematic
    };

    struct Rigidbody3DComponent
    {
        OLO_SERIALIZE(Key, "BodyType")
        OLO_PROPERTY(Name = "BodyType", Type = "int", Get = "static_cast<int>(comp.m_Type)", Set = "comp.m_Type = static_cast<BodyType3D>({v})")
        BodyType3D m_Type = BodyType3D::Static;
        u32 m_LayerID = 0;
        OLO_PROPERTY()
        f32 m_Mass = 1.0f;
        OLO_PROPERTY()
        f32 m_LinearDrag = 0.01f;
        OLO_PROPERTY()
        f32 m_AngularDrag = 0.05f;
        OLO_PROPERTY()
        bool m_DisableGravity = false;
        OLO_PROPERTY()
        bool m_IsTrigger = false;
        EActorAxis m_LockedAxes = EActorAxis::None;

        glm::vec3 m_InitialLinearVelocity = { 0.0f, 0.0f, 0.0f };
        glm::vec3 m_InitialAngularVelocity = { 0.0f, 0.0f, 0.0f };

        f32 m_MaxLinearVelocity = 500.0f;
        f32 m_MaxAngularVelocity = 50.0f;

        // Storage for runtime - Jolt BodyID token for safe access
        OLO_SERIALIZE(Skip)
        u64 m_RuntimeBodyToken = 0;

        Rigidbody3DComponent() = default;
        Rigidbody3DComponent(const Rigidbody3DComponent&) = default;

        // m_RuntimeBodyToken is a Jolt body ID assigned on Play; excluded from
        // authored-state equality so play-mode enter/exit doesn't show as a change.
        auto operator==(const Rigidbody3DComponent& other) const -> bool
        {
            return m_Type == other.m_Type && m_LayerID == other.m_LayerID && Math::BitwiseEqual(m_Mass, other.m_Mass) && Math::BitwiseEqual(m_LinearDrag, other.m_LinearDrag) && Math::BitwiseEqual(m_AngularDrag, other.m_AngularDrag) && m_DisableGravity == other.m_DisableGravity && m_IsTrigger == other.m_IsTrigger && m_LockedAxes == other.m_LockedAxes && Math::BitwiseEqual(m_InitialLinearVelocity, other.m_InitialLinearVelocity) && Math::BitwiseEqual(m_InitialAngularVelocity, other.m_InitialAngularVelocity) && Math::BitwiseEqual(m_MaxLinearVelocity, other.m_MaxLinearVelocity) && Math::BitwiseEqual(m_MaxAngularVelocity, other.m_MaxAngularVelocity);
        }
    };

    struct BoxCollider3DComponent
    {
        OLO_PROPERTY()
        glm::vec3 m_HalfExtents = { 0.5f, 0.5f, 0.5f };
        OLO_PROPERTY()
        glm::vec3 m_Offset = { 0.0f, 0.0f, 0.0f };

        // Physics material properties. OLO_SERIALIZE(Flatten) is consumed only by the cpp26-reflection
        // experiment (the shipping OloHeaderTool ignores it); it flattens StaticFriction/DynamicFriction/
        // Restitution/Density to the collider level to match the engine's hand-written serializer, which
        // persists all four (Density included as of the SceneSerializer.cpp dropped-field fix).
        OLO_SERIALIZE(Flatten)
        ColliderMaterial m_Material{};

        BoxCollider3DComponent() = default;
        BoxCollider3DComponent(const BoxCollider3DComponent&) = default;

        auto operator==(const BoxCollider3DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };

    struct SphereCollider3DComponent
    {
        OLO_PROPERTY()
        f32 m_Radius = 0.5f;
        OLO_PROPERTY()
        glm::vec3 m_Offset = { 0.0f, 0.0f, 0.0f };

        // Physics material properties. OLO_SERIALIZE(Flatten) is consumed only by the cpp26-reflection
        // experiment (the shipping OloHeaderTool ignores it); it flattens StaticFriction/DynamicFriction/
        // Restitution/Density to the collider level to match the engine's hand-written serializer, which
        // persists all four (Density included as of the SceneSerializer.cpp dropped-field fix).
        OLO_SERIALIZE(Flatten)
        ColliderMaterial m_Material{};

        SphereCollider3DComponent() = default;
        SphereCollider3DComponent(const SphereCollider3DComponent&) = default;

        auto operator==(const SphereCollider3DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };

    struct CapsuleCollider3DComponent
    {
        OLO_PROPERTY()
        f32 m_Radius = 0.5f;
        OLO_PROPERTY()
        f32 m_HalfHeight = 1.0f;
        OLO_PROPERTY()
        glm::vec3 m_Offset = { 0.0f, 0.0f, 0.0f };

        // Physics material properties. OLO_SERIALIZE(Flatten) is consumed only by the cpp26-reflection
        // experiment (the shipping OloHeaderTool ignores it); it flattens StaticFriction/DynamicFriction/
        // Restitution/Density to the collider level to match the engine's hand-written serializer, which
        // persists all four (Density included as of the SceneSerializer.cpp dropped-field fix).
        OLO_SERIALIZE(Flatten)
        ColliderMaterial m_Material{};

        CapsuleCollider3DComponent() = default;
        CapsuleCollider3DComponent(const CapsuleCollider3DComponent&) = default;

        auto operator==(const CapsuleCollider3DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };

    struct MeshCollider3DComponent
    {
        AssetHandle m_ColliderAsset = 0; // Reference to MeshColliderAsset
        glm::vec3 m_Offset = { 0.0f, 0.0f, 0.0f };
        glm::vec3 m_Scale = { 1.0f, 1.0f, 1.0f };

        // Physics material properties. OLO_SERIALIZE(Flatten) is consumed only by the cpp26-reflection
        // experiment (the shipping OloHeaderTool ignores it); it flattens StaticFriction/DynamicFriction/
        // Restitution/Density to the collider level to match the engine's hand-written serializer, which
        // persists all four (Density included as of the SceneSerializer.cpp dropped-field fix).
        OLO_SERIALIZE(Flatten)
        ColliderMaterial m_Material{};

        // Collision complexity setting
        bool m_UseComplexAsSimple = false; // If true, use triangle mesh for dynamic bodies
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;
        OLO_SERIALIZE(Skip)
        u32 Pad2 = 0;

        MeshCollider3DComponent() = default;
        MeshCollider3DComponent(const MeshCollider3DComponent&) = default;
        explicit MeshCollider3DComponent(AssetHandle colliderAsset) : m_ColliderAsset(colliderAsset) {}

        auto operator==(const MeshCollider3DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(MeshCollider3DComponent) == 56, "MeshCollider3DComponent must have no padding: see BitwiseEqualLayoutTest");

    struct ConvexMeshCollider3DComponent
    {
        AssetHandle m_ColliderAsset = 0; // Reference to MeshColliderAsset
        glm::vec3 m_Offset = { 0.0f, 0.0f, 0.0f };
        glm::vec3 m_Scale = { 1.0f, 1.0f, 1.0f };

        // Physics material properties. OLO_SERIALIZE(Flatten) is consumed only by the cpp26-reflection
        // experiment (the shipping OloHeaderTool ignores it); it flattens StaticFriction/DynamicFriction/
        // Restitution/Density to the collider level to match the engine's hand-written serializer, which
        // persists all four (Density included as of the SceneSerializer.cpp dropped-field fix).
        OLO_SERIALIZE(Flatten)
        ColliderMaterial m_Material{};

        // Convex hull settings
        f32 m_ConvexRadius = 0.05f; // Jolt convex radius for shape rounding
        u32 m_MaxVertices = 256;    // Maximum vertices in convex hull

        ConvexMeshCollider3DComponent() = default;
        ConvexMeshCollider3DComponent(const ConvexMeshCollider3DComponent&) = default;
        explicit ConvexMeshCollider3DComponent(AssetHandle colliderAsset) : m_ColliderAsset(colliderAsset) {}

        auto operator==(const ConvexMeshCollider3DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };

    struct TriangleMeshCollider3DComponent
    {
        AssetHandle m_ColliderAsset = 0; // Reference to MeshColliderAsset
        glm::vec3 m_Offset = { 0.0f, 0.0f, 0.0f };
        glm::vec3 m_Scale = { 1.0f, 1.0f, 1.0f };

        // Physics material properties. OLO_SERIALIZE(Flatten) is consumed only by the cpp26-reflection
        // experiment (the shipping OloHeaderTool ignores it); it flattens StaticFriction/DynamicFriction/
        // Restitution/Density to the collider level to match the engine's hand-written serializer, which
        // persists all four (Density included as of the SceneSerializer.cpp dropped-field fix).
        OLO_SERIALIZE(Flatten)
        ColliderMaterial m_Material{};

        // Triangle mesh is always static - no additional settings needed

        TriangleMeshCollider3DComponent() = default;
        TriangleMeshCollider3DComponent(const TriangleMeshCollider3DComponent&) = default;
        explicit TriangleMeshCollider3DComponent(AssetHandle colliderAsset) : m_ColliderAsset(colliderAsset) {}

        auto operator==(const TriangleMeshCollider3DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };

    struct CharacterController3DComponent
    {
        OLO_PROPERTY(Name = "SlopeLimit")
        f32 m_SlopeLimitDeg = 45.0f;
        OLO_PROPERTY()
        f32 m_StepOffset = 0.4f;
        OLO_PROPERTY()
        f32 m_JumpPower = 8.0f;
        u32 m_LayerID = 0;

        OLO_PROPERTY()
        bool m_DisableGravity = false;
        bool m_ControlMovementInAir = false;
        bool m_ControlRotationInAir = false;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;

        CharacterController3DComponent() = default;
        CharacterController3DComponent(const CharacterController3DComponent&) = default;

        auto operator==(const CharacterController3DComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(CharacterController3DComponent) == 20, "CharacterController3DComponent must have no padding: see BitwiseEqualLayoutTest");

    // Two-body constraint types backed by Jolt's constraint library.
    enum class JointType3D
    {
        Fixed = 0,     // Welds two bodies rigidly (all 6 DOF locked).
        Point,         // Ball-socket: keeps the two anchors coincident, rotation free.
        Distance,      // Keeps the two anchors within [MinDistance, MaxDistance].
        Hinge,         // Rotation only about Axis, with optional angle limits.
        Slider,        // Translation only along Axis, with optional limits (prismatic).
        Cone,          // Ball-socket whose twist axis is limited to a cone half-angle.
        SwingTwist,    // Ragdoll cone + twist: separate swing cone half-angles and a twist range about Axis.
        SixDOF,        // Fully configurable: each of 3 translation + 3 rotation DOF is Locked/Limited/Free.
        Pulley,        // Two bodies over two fixed world points: keeps Length1 + Ratio*Length2 within [Min,Max].
        Gear,          // Couples two bodies' rotation about their axes by a ratio (body-to-body v1; no tooth-tracking).
        RackAndPinion, // Couples the connected body's rotation (pinion) to this body's translation (rack), by a ratio.
        Path           // Constrains this body to follow a parametric Hermite path relative to the connected/world body.
    };

    // Per-axis constraint mode for a SixDOF joint (one of the six degrees of
    // freedom). Maps to Jolt's MakeFixedAxis / SetLimitedAxis / MakeFreeAxis.
    // Serialized as int — keep the underlying values stable.
    enum class JointAxisMode
    {
        Locked = 0, // Axis fixed at 0 — no motion on this DOF (Jolt MakeFixedAxis).
        Limited,    // Axis constrained to the authored [min, max] (Jolt SetLimitedAxis).
        Free        // Axis unconstrained (Jolt MakeFreeAxis).
    };

    // Drive mode for a powered Hinge / Slider joint. Off leaves the joint free
    // (any authored friction still resists motion); Velocity drives toward a
    // target angular / linear velocity, limited by the max motor torque / force;
    // Position drives toward a target angle / offset via the motor spring.
    // Serialized as int — keep the underlying values stable.
    enum class JointMotorMode
    {
        Off = 0,  // Motor disabled; friction (if any) still resists motion.
        Velocity, // Drive to a target velocity, capped by max motor torque/force.
        Position  // Drive to a target angle/position via the motor spring.
    };

    // How a Path joint constrains the orientation of the path-following body
    // (issue #308). Mirrors Jolt's EPathRotationConstraintType — the underlying
    // values map 1:1, so keep them in sync (serialized as int). Free leaves the
    // body's rotation unconstrained (it slides along the path but spins freely);
    // the ConstrainAround* modes allow rotation only about the path frame's
    // tangent / normal / binormal at the attachment point; ConstrainToPath locks
    // the body to follow the path's tangent and normal; FullyConstrained welds
    // the body's rotation to the connected (body 1) rotation.
    enum class JointPathRotationMode
    {
        Free = 0,                // Rotation unconstrained.
        ConstrainAroundTangent,  // Rotate only about the path tangent (following the path).
        ConstrainAroundNormal,   // Rotate only about the path normal.
        ConstrainAroundBinormal, // Rotate only about the path binormal.
        ConstrainToPath,         // Follow the path's tangent + normal (2 rotational DOF removed).
        FullyConstrained         // Weld rotation to the connected body.
    };

    // Connects this entity's rigidbody to another body (or the world) with a Jolt
    // two-body constraint. The constraint is created in a second pass at runtime
    // start, once every JoltBody exists (both endpoints must be present). Anchors
    // are authored in each body's local space (relative to the entity origin);
    // m_Axis is the primary axis (hinge axis / slide axis / cone twist axis) in
    // this entity's local space. A zero m_ConnectedEntity anchors the joint to the
    // world (JPH::Body::sFixedToWorld). The owning entity must have a
    // Rigidbody3DComponent to be a constraint endpoint.
    struct PhysicsJoint3DComponent
    {
        OLO_SERIALIZE(Key, "JointType")
        OLO_PROPERTY(Name = "JointType", Type = "int", Get = "static_cast<int>(comp.m_Type)", Set = "comp.m_Type = static_cast<JointType3D>({v})")
        JointType3D m_Type = JointType3D::Fixed;

        // The other body this joint connects to. 0 = connect to the world.
        UUID m_ConnectedEntity = 0;

        // Anchor on this body / the connected body, in their respective local spaces.
        OLO_PROPERTY()
        glm::vec3 m_LocalAnchorA = { 0.0f, 0.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec3 m_LocalAnchorB = { 0.0f, 0.0f, 0.0f };

        // Primary axis in this body's local space — hinge axis (Hinge), slide axis
        // (Slider), or twist axis (Cone). Unused by Fixed / Point / Distance.
        OLO_PROPERTY()
        glm::vec3 m_Axis = { 0.0f, 1.0f, 0.0f };

        // Distance joint: allowed separation range (meters). A negative value means
        // "use the initial anchor distance" (Jolt convention), giving a rigid link.
        OLO_PROPERTY()
        f32 m_MinDistance = 0.0f;
        OLO_PROPERTY()
        f32 m_MaxDistance = 1.0f;

        // Hinge joint: rotation limits about the hinge axis (degrees). Jolt clamps
        // min to [-180, 0] and max to [0, 180]; the full range disables the limit.
        OLO_PROPERTY()
        f32 m_HingeMinAngleDeg = -180.0f;
        OLO_PROPERTY()
        f32 m_HingeMaxAngleDeg = 180.0f;

        // Slider joint: translation limits along the slide axis (meters), measured
        // from the position where the two anchors coincide.
        OLO_PROPERTY()
        f32 m_SliderMinLimit = 0.0f;
        OLO_PROPERTY()
        f32 m_SliderMaxLimit = 1.0f;

        // Cone joint: half-angle of the allowed twist cone (degrees).
        OLO_PROPERTY()
        f32 m_ConeHalfAngleDeg = 45.0f;

        // Breakable joints. At runtime the per-step constraint impulse is read
        // back from Jolt, converted to an average force/torque (impulse / dt),
        // and compared against these thresholds; when either is exceeded the
        // constraint is removed and a JointBrokeEvent (Physics3D/PhysicsEvents.h)
        // is published on the Scene's GameplayEventBus. A non-positive threshold
        // (<= 0) means "disabled" — that axis never breaks the joint. Both
        // default to 0, so an authored joint is unbreakable until a designer
        // opts in. m_BreakForce is in newtons, m_BreakTorque in newton-metres.
        OLO_PROPERTY()
        f32 m_BreakForce = 0.0f;
        OLO_PROPERTY()
        f32 m_BreakTorque = 0.0f;

        // Powered joint motors + friction (issue #308). Only the Hinge and
        // Slider arms of JoltScene::CreateConstraint read these; other joint types
        // ignore them. The motor is configured once from these authored fields at
        // constraint-creation time and left running — no per-frame scripting needed
        // for v1.
        //
        // Hinge motor (acts about the hinge axis). m_HingeMotorMode selects the
        // drive: Off leaves the hinge free, Velocity drives toward
        // m_HingeMotorTargetVelocityDeg (deg/s), Position drives toward
        // m_HingeMotorTargetAngleDeg (deg, clamped to the angle limits).
        // m_HingeMaxMotorTorque (N·m, >= 0) caps the torque the motor may apply —
        // 0 leaves the motor without authority, so set it when enabling a motor.
        // m_HingeMaxFrictionTorque (N·m, >= 0) resists rotation when the motor is
        // Off (Jolt ignores friction while a motor drives the joint).
        OLO_PROPERTY(Name = "HingeMotorMode", Type = "int", Get = "static_cast<int>(comp.m_HingeMotorMode)", Set = "comp.m_HingeMotorMode = static_cast<JointMotorMode>({v})")
        JointMotorMode m_HingeMotorMode = JointMotorMode::Off;
        OLO_PROPERTY()
        f32 m_HingeMotorTargetVelocityDeg = 0.0f;
        OLO_PROPERTY()
        f32 m_HingeMotorTargetAngleDeg = 0.0f;
        OLO_PROPERTY()
        f32 m_HingeMaxMotorTorque = 0.0f;
        OLO_PROPERTY()
        f32 m_HingeMaxFrictionTorque = 0.0f;

        // Springy (soft) hinge limits (Jolt mLimitsSpringSettings). A frequency
        // > 0 turns the angle limits into a spring: exceeding a limit is allowed
        // and a restoring torque at this oscillation frequency (Hz) pulls the
        // joint back. 0 (the default, matching Jolt) keeps the limits hard.
        // Damping is the spring's damping ratio (0 = undamped/bouncy,
        // 1 = critical); ignored while the frequency is 0. The spring only acts
        // when the limits do — a full-range [-180, 180] hinge has no limit to
        // soften.
        OLO_PROPERTY()
        f32 m_HingeLimitSpringFrequency = 0.0f;
        OLO_PROPERTY()
        f32 m_HingeLimitSpringDamping = 0.0f;

        // Slider motor (acts along the slide axis) — same shape as the hinge.
        // Velocity drives toward m_SliderMotorTargetVelocity (m/s), Position toward
        // m_SliderMotorTargetPosition (m, clamped to the slide limits).
        // m_SliderMaxMotorForce (N, >= 0) caps the motor force; 0 = no authority.
        // m_SliderMaxFrictionForce (N, >= 0) resists sliding when the motor is Off.
        OLO_PROPERTY(Name = "SliderMotorMode", Type = "int", Get = "static_cast<int>(comp.m_SliderMotorMode)", Set = "comp.m_SliderMotorMode = static_cast<JointMotorMode>({v})")
        JointMotorMode m_SliderMotorMode = JointMotorMode::Off;
        OLO_PROPERTY()
        f32 m_SliderMotorTargetVelocity = 0.0f;
        OLO_PROPERTY()
        f32 m_SliderMotorTargetPosition = 0.0f;
        OLO_PROPERTY()
        f32 m_SliderMaxMotorForce = 0.0f;
        OLO_PROPERTY()
        f32 m_SliderMaxFrictionForce = 0.0f;

        // Springy (soft) slider limits — same shape as the hinge: a frequency
        // > 0 makes the translation limits soft springs, 0 keeps them hard.
        OLO_PROPERTY()
        f32 m_SliderLimitSpringFrequency = 0.0f;
        OLO_PROPERTY()
        f32 m_SliderLimitSpringDamping = 0.0f;

        // SwingTwist joint (ragdoll cone + twist). m_Axis is the twist axis; a
        // plane axis perpendicular to it is derived automatically. The swing is
        // confined by an (elliptical) cone whose two half-angles need not be
        // equal — m_SwingNormalHalfAngleDeg about the derived plane normal and
        // m_SwingPlaneHalfAngleDeg in the plane — and the twist about m_Axis is
        // limited to [m_TwistMinAngleDeg, m_TwistMaxAngleDeg]. Angles in degrees;
        // half-cone angles clamp to [0, 180], twist angles to [-180, 180].
        OLO_PROPERTY()
        f32 m_SwingNormalHalfAngleDeg = 45.0f;
        OLO_PROPERTY()
        f32 m_SwingPlaneHalfAngleDeg = 45.0f;
        OLO_PROPERTY()
        f32 m_TwistMinAngleDeg = -45.0f;
        OLO_PROPERTY()
        f32 m_TwistMaxAngleDeg = 45.0f;

        // SixDOF joint — fully configurable per-axis. The constraint frame's X
        // axis is m_Axis (normalized); the other two axes (Y, Z) are derived
        // perpendicular. Each translation and rotation DOF has a mode: Locked
        // (fixed at 0), Limited (clamped to the matching min/max below), or Free
        // (unconstrained). Default: every axis Locked → behaves as a rigid weld
        // until a designer opens a DOF.
        OLO_PROPERTY(Name = "SixDOFTransXMode", Type = "int", Get = "static_cast<int>(comp.m_SixDOFTransXMode)", Set = "comp.m_SixDOFTransXMode = static_cast<JointAxisMode>({v})")
        JointAxisMode m_SixDOFTransXMode = JointAxisMode::Locked;
        OLO_PROPERTY(Name = "SixDOFTransYMode", Type = "int", Get = "static_cast<int>(comp.m_SixDOFTransYMode)", Set = "comp.m_SixDOFTransYMode = static_cast<JointAxisMode>({v})")
        JointAxisMode m_SixDOFTransYMode = JointAxisMode::Locked;
        OLO_PROPERTY(Name = "SixDOFTransZMode", Type = "int", Get = "static_cast<int>(comp.m_SixDOFTransZMode)", Set = "comp.m_SixDOFTransZMode = static_cast<JointAxisMode>({v})")
        JointAxisMode m_SixDOFTransZMode = JointAxisMode::Locked;
        OLO_PROPERTY(Name = "SixDOFRotXMode", Type = "int", Get = "static_cast<int>(comp.m_SixDOFRotXMode)", Set = "comp.m_SixDOFRotXMode = static_cast<JointAxisMode>({v})")
        JointAxisMode m_SixDOFRotXMode = JointAxisMode::Locked;
        OLO_PROPERTY(Name = "SixDOFRotYMode", Type = "int", Get = "static_cast<int>(comp.m_SixDOFRotYMode)", Set = "comp.m_SixDOFRotYMode = static_cast<JointAxisMode>({v})")
        JointAxisMode m_SixDOFRotYMode = JointAxisMode::Locked;
        OLO_PROPERTY(Name = "SixDOFRotZMode", Type = "int", Get = "static_cast<int>(comp.m_SixDOFRotZMode)", Set = "comp.m_SixDOFRotZMode = static_cast<JointAxisMode>({v})")
        JointAxisMode m_SixDOFRotZMode = JointAxisMode::Locked;

        // Per-axis limits used only by SixDOF axes in Limited mode. Translation
        // in meters (component frame), rotation in degrees. Each component's min
        // should be <= its max (an inverted range is treated as Locked by Jolt).
        OLO_PROPERTY()
        glm::vec3 m_SixDOFTranslationMin = { -0.5f, -0.5f, -0.5f };
        OLO_PROPERTY()
        glm::vec3 m_SixDOFTranslationMax = { 0.5f, 0.5f, 0.5f };
        OLO_PROPERTY()
        glm::vec3 m_SixDOFRotationMinDeg = { -45.0f, -45.0f, -45.0f };
        OLO_PROPERTY()
        glm::vec3 m_SixDOFRotationMaxDeg = { 45.0f, 45.0f, 45.0f };

        // Whether the two bodies this joint connects still collide with each
        // other (issue #308). Defaults to true, so existing scenes are
        // unchanged; a designer unticks it to let the jointed bodies overlap —
        // the usual choice for ragdoll links and tightly-coupled mechanisms.
        // Jolt has no per-constraint "collide connected" flag for two-body
        // constraints, so JoltScene::ApplyJointCollisionFilters implements it
        // with a shared collision group + GroupFilterTable that disables exactly
        // the authored no-collide pairs. Ignored for a world anchor
        // (m_ConnectedEntity == 0): there is no second body to filter against.
        OLO_PROPERTY()
        bool m_CollideConnected = true;

        // Pulley joint (issue #308). Connects two bodies over two fixed
        // world-space points, like a rope through two pulleys: the constraint
        // keeps Length1 + Ratio*Length2 within [MinLength, MaxLength], where
        // Length1 = |worldAnchorA - FixedPointA| (this body, anchored at
        // m_LocalAnchorA) and Length2 = |worldAnchorB - FixedPointB| (the
        // connected body, anchored at m_LocalAnchorB). Unlike the local-space
        // anchors above, the two fixed points are authored in WORLD space — they
        // are level-fixed hooks, not body-relative. m_PulleyRatio is the
        // block-and-tackle ratio applied to segment B. A negative min/max length
        // means "use the segment length at constraint-creation time" (Jolt's
        // auto convention); the default max of -1 makes a rope that can contract
        // but not extend.
        OLO_PROPERTY()
        glm::vec3 m_PulleyFixedPointA = { 0.0f, 0.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec3 m_PulleyFixedPointB = { 0.0f, 0.0f, 0.0f };
        OLO_PROPERTY()
        f32 m_PulleyRatio = 1.0f;
        OLO_PROPERTY()
        f32 m_PulleyMinLength = 0.0f;
        OLO_PROPERTY()
        f32 m_PulleyMaxLength = -1.0f;

        // Gear / RackAndPinion joints (issue #308), body-to-body v1 form.
        // Both couple two bodies that are EACH already constrained by their own
        // joint entity (a Hinge per gear; a Hinge on the pinion + a Slider on the
        // rack) — the coupling only relates their motion rates, it does not pin
        // the bodies, so the companion joints are required:
        //   - Gear: this body's rotation about m_Axis is geared to the connected
        //     body's rotation about m_ConnectedAxis with ratio m_GearRatio
        //     (Jolt convention: connectedRotation = -ratio * thisRotation).
        //   - RackAndPinion: the CONNECTED body is the pinion (rotates about
        //     m_ConnectedAxis) and THIS body is the rack (slides along m_Axis);
        //     pinionRotation = m_GearRatio * rackTranslation.
        // m_ConnectedAxis is in the connected body's local space (mirrors how
        // m_Axis is in this body's local space). A world anchor
        // (m_ConnectedEntity == 0) is rejected for these types — both need a
        // real second body. v1 limitation: Jolt can reference the companion
        // Hinge/Slider constraints to cancel numerical drift (SetConstraints);
        // the component model has no "reference two other joint entities"
        // concept, so this form omits that and may drift over long runs.
        OLO_PROPERTY()
        glm::vec3 m_ConnectedAxis = { 0.0f, 1.0f, 0.0f };
        OLO_PROPERTY()
        f32 m_GearRatio = 1.0f;

        // Path joint (issue #308). This body (Jolt body 2) is constrained to
        // follow a parametric Hermite curve defined relative to the connected
        // body (body 1) — or relative to the world for a world anchor
        // (m_ConnectedEntity == 0). m_PathPoints are the control points, authored
        // in the connected body's local space (world space for a world anchor)
        // and offset by m_LocalAnchorB; JoltScene::CreateConstraint builds a
        // Catmull-Rom Hermite spline through them (tangents from central
        // differences, per-point normals derived perpendicular to the tangent so
        // Jolt's binormal never degenerates). At least two points are required;
        // a path with fewer is skipped at creation. m_PathIsLooping connects the
        // last point back to the first (which must differ) and is downgraded to
        // a non-looping path when there are fewer than three points. The points
        // vector is not OLO_PROPERTY-annotated (variable length); scripts author
        // it through the Lua `pathPoints` table accessor instead.
        TArray<glm::vec3> m_PathPoints;
        OLO_PROPERTY()
        bool m_PathIsLooping = false;

        // How the body's rotation is constrained while it follows the path.
        OLO_PROPERTY(Name = "PathRotationMode", Type = "int", Get = "static_cast<int>(comp.m_PathRotationMode)", Set = "comp.m_PathRotationMode = static_cast<JointPathRotationMode>({v})")
        JointPathRotationMode m_PathRotationMode = JointPathRotationMode::Free;

        // Powered path motor (drives this body ALONG the path) + friction,
        // mirroring the Hinge/Slider motors. m_PathMotorMode selects the drive:
        // Off leaves the body free to slide (any m_PathMaxFrictionForce still
        // resists it), Velocity drives toward m_PathMotorTargetVelocity (m/s
        // along the path tangent), Position drives toward m_PathMotorTargetFraction
        // (a path fraction; the valid range is [0, point count] for a non-looping
        // path — see Jolt PathConstraintPath::GetPathMaxFraction — and any value
        // for a looping path, where the constraint wraps). m_PathMaxMotorForce
        // (N, >= 0) caps the motor force; 0 leaves the motor without authority,
        // so set it when enabling a motor. m_PathMaxFrictionForce (N, >= 0)
        // resists sliding only when the motor is Off (Jolt ignores friction while
        // a motor drives the joint). The Position motor uses Jolt's default motor
        // spring (2 Hz, critically damped), matching the Hinge/Slider position
        // motors — no per-joint spring tuning in v1.
        OLO_PROPERTY(Name = "PathMotorMode", Type = "int", Get = "static_cast<int>(comp.m_PathMotorMode)", Set = "comp.m_PathMotorMode = static_cast<JointMotorMode>({v})")
        JointMotorMode m_PathMotorMode = JointMotorMode::Off;
        OLO_PROPERTY()
        f32 m_PathMotorTargetVelocity = 0.0f;
        OLO_PROPERTY()
        f32 m_PathMotorTargetFraction = 0.0f;
        OLO_PROPERTY()
        f32 m_PathMaxMotorForce = 0.0f;
        OLO_PROPERTY()
        f32 m_PathMaxFrictionForce = 0.0f;

        // Storage for runtime - non-zero once the Jolt constraint has been created.
        // Excluded from authored-state equality so play-mode enter/exit doesn't show
        // as a change (mirrors Rigidbody3DComponent::m_RuntimeBodyToken). Cleared
        // back to 0 when the constraint breaks at runtime (see JoltScene).
        OLO_SERIALIZE(Skip)
        u64 m_RuntimeConstraintToken = 0;

        PhysicsJoint3DComponent() = default;
        PhysicsJoint3DComponent(const PhysicsJoint3DComponent&) = default;

        auto operator==(const PhysicsJoint3DComponent& other) const -> bool
        {
            return m_Type == other.m_Type && m_ConnectedEntity == other.m_ConnectedEntity && Math::BitwiseEqual(m_LocalAnchorA, other.m_LocalAnchorA) && Math::BitwiseEqual(m_LocalAnchorB, other.m_LocalAnchorB) && Math::BitwiseEqual(m_Axis, other.m_Axis) && Math::BitwiseEqual(m_MinDistance, other.m_MinDistance) && Math::BitwiseEqual(m_MaxDistance, other.m_MaxDistance) && Math::BitwiseEqual(m_HingeMinAngleDeg, other.m_HingeMinAngleDeg) && Math::BitwiseEqual(m_HingeMaxAngleDeg, other.m_HingeMaxAngleDeg) && Math::BitwiseEqual(m_SliderMinLimit, other.m_SliderMinLimit) && Math::BitwiseEqual(m_SliderMaxLimit, other.m_SliderMaxLimit) && Math::BitwiseEqual(m_ConeHalfAngleDeg, other.m_ConeHalfAngleDeg) && Math::BitwiseEqual(m_BreakForce, other.m_BreakForce) && Math::BitwiseEqual(m_BreakTorque, other.m_BreakTorque) && m_HingeMotorMode == other.m_HingeMotorMode && Math::BitwiseEqual(m_HingeMotorTargetVelocityDeg, other.m_HingeMotorTargetVelocityDeg) && Math::BitwiseEqual(m_HingeMotorTargetAngleDeg, other.m_HingeMotorTargetAngleDeg) && Math::BitwiseEqual(m_HingeMaxMotorTorque, other.m_HingeMaxMotorTorque) && Math::BitwiseEqual(m_HingeMaxFrictionTorque, other.m_HingeMaxFrictionTorque) && Math::BitwiseEqual(m_HingeLimitSpringFrequency, other.m_HingeLimitSpringFrequency) && Math::BitwiseEqual(m_HingeLimitSpringDamping, other.m_HingeLimitSpringDamping) && m_SliderMotorMode == other.m_SliderMotorMode && Math::BitwiseEqual(m_SliderMotorTargetVelocity, other.m_SliderMotorTargetVelocity) && Math::BitwiseEqual(m_SliderMotorTargetPosition, other.m_SliderMotorTargetPosition) && Math::BitwiseEqual(m_SliderMaxMotorForce, other.m_SliderMaxMotorForce) && Math::BitwiseEqual(m_SliderMaxFrictionForce, other.m_SliderMaxFrictionForce) && Math::BitwiseEqual(m_SliderLimitSpringFrequency, other.m_SliderLimitSpringFrequency) && Math::BitwiseEqual(m_SliderLimitSpringDamping, other.m_SliderLimitSpringDamping) && Math::BitwiseEqual(m_SwingNormalHalfAngleDeg, other.m_SwingNormalHalfAngleDeg) && Math::BitwiseEqual(m_SwingPlaneHalfAngleDeg, other.m_SwingPlaneHalfAngleDeg) && Math::BitwiseEqual(m_TwistMinAngleDeg, other.m_TwistMinAngleDeg) && Math::BitwiseEqual(m_TwistMaxAngleDeg, other.m_TwistMaxAngleDeg) && m_SixDOFTransXMode == other.m_SixDOFTransXMode && m_SixDOFTransYMode == other.m_SixDOFTransYMode && m_SixDOFTransZMode == other.m_SixDOFTransZMode && m_SixDOFRotXMode == other.m_SixDOFRotXMode && m_SixDOFRotYMode == other.m_SixDOFRotYMode && m_SixDOFRotZMode == other.m_SixDOFRotZMode && Math::BitwiseEqual(m_SixDOFTranslationMin, other.m_SixDOFTranslationMin) && Math::BitwiseEqual(m_SixDOFTranslationMax, other.m_SixDOFTranslationMax) && Math::BitwiseEqual(m_SixDOFRotationMinDeg, other.m_SixDOFRotationMinDeg) && Math::BitwiseEqual(m_SixDOFRotationMaxDeg, other.m_SixDOFRotationMaxDeg) && m_CollideConnected == other.m_CollideConnected && Math::BitwiseEqual(m_PulleyFixedPointA, other.m_PulleyFixedPointA) && Math::BitwiseEqual(m_PulleyFixedPointB, other.m_PulleyFixedPointB) && Math::BitwiseEqual(m_PulleyRatio, other.m_PulleyRatio) && Math::BitwiseEqual(m_PulleyMinLength, other.m_PulleyMinLength) && Math::BitwiseEqual(m_PulleyMaxLength, other.m_PulleyMaxLength) && Math::BitwiseEqual(m_ConnectedAxis, other.m_ConnectedAxis) && Math::BitwiseEqual(m_GearRatio, other.m_GearRatio) && m_PathPoints.Num() == other.m_PathPoints.Num() && std::equal(m_PathPoints.begin(), m_PathPoints.end(), other.m_PathPoints.begin(), [](const glm::vec3& a, const glm::vec3& b)
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          { return Math::BitwiseEqual(a, b); }) &&
                   m_PathIsLooping == other.m_PathIsLooping && m_PathRotationMode == other.m_PathRotationMode && m_PathMotorMode == other.m_PathMotorMode && Math::BitwiseEqual(m_PathMotorTargetVelocity, other.m_PathMotorTargetVelocity) && Math::BitwiseEqual(m_PathMotorTargetFraction, other.m_PathMotorTargetFraction) && Math::BitwiseEqual(m_PathMaxMotorForce, other.m_PathMaxMotorForce) && Math::BitwiseEqual(m_PathMaxFrictionForce, other.m_PathMaxFrictionForce);
        }
    };

    // Breakable / destructible object (issue #459). An entity carrying this
    // shatters into physical debris when its structural integrity (m_Health)
    // reaches 0 — driven by DestructibleSystem::ApplyDamage, a consumed
    // EntityKilledEvent (combat kill), or a JointBrokeEvent (a breakable joint on
    // the entity giving way). On break the DestructibleSystem spawns
    // m_ChunkCount debris entities (mesh + box collider + dynamic rigidbody on the
    // Jolt DEBRIS layer), pushes them out with m_ExplosionImpulse, and destroys
    // the source (unless m_DestroyOnBreak is false). It does NOT fracture the mesh
    // at runtime — debris uses the pre-authored m_ChunkMesh, else the object's own
    // mesh scaled down, else a cube primitive. See docs/adr/0013 and
    // docs/agent-rules/destructible-debris.md. All-trivial: scene YAML round-trips
    // automatically; save-games persist it via SaveGameComponentSerializer.
    struct DestructibleComponent
    {
        // Structural integrity. Reaching 0 shatters the object exactly once.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f)
        f32 m_Health = 100.0f;

        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f)
        f32 m_MaxHealth = 100.0f;

        // Hits weaker than this are ignored (chip resistance). 0 = every hit lands.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f)
        f32 m_DamageThreshold = 0.0f;

        // Pre-fractured chunk mesh (a MeshSource asset). 0 = reuse the object's own
        // mesh scaled down, else a cube primitive.
        OLO_PROPERTY()
        AssetHandle m_ChunkMesh = 0;

        // Debris pieces spawned per break, before the global live-debris budget.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0, Max = 64)
        u32 m_ChunkCount = 8;

        // Debris piece size relative to the object (also its collider half-extent).
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 10.0f)
        f32 m_ChunkScale = 0.25f;

        // Mass of each debris piece.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.001f)
        f32 m_ChunkMass = 1.0f;

        // Outward impulse magnitude applied to each piece at spawn.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f)
        f32 m_ExplosionImpulse = 4.0f;

        // Seconds each debris piece lives before cleanup (<=0 = engine default).
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f)
        f32 m_DebrisLifetime = 6.0f;

        // Also shatter when a breakable joint on this entity breaks.
        OLO_PROPERTY()
        bool m_BreakOnJointBreak = true;

        // Destroy the source entity on break (false = keep it, just emit debris).
        OLO_PROPERTY()
        bool m_DestroyOnBreak = true;

        // Runtime: true once shattered, so a break fires exactly once. Persisted in
        // save-games (a saved-broken object must not re-shatter) but not scene YAML.
        OLO_SERIALIZE(Skip)
        bool m_Broken = false;

        // Runtime: a break was requested (damage/kill/joint) and is pending the
        // next DestructibleSystem tick. A plain field write, so event handlers may
        // set it mid-iteration without a structural change.
        OLO_SERIALIZE(Skip)
        bool m_PendingBreak = false;

        DestructibleComponent() = default;
        DestructibleComponent(const DestructibleComponent&) = default;

        // Compare AUTHORED fields only, field-by-field (the Boat/Aircraft/Boid
        // pattern). Excludes the runtime m_Broken / m_PendingBreak flags so a
        // play-mode enter/exit is not seen as an authored change, and avoids a
        // whole-struct BitwiseEqual that would compare indeterminate padding bytes.
        auto operator==(const DestructibleComponent& other) const -> bool
        {
            return Math::BitwiseEqual(m_Health, other.m_Health) && Math::BitwiseEqual(m_MaxHealth, other.m_MaxHealth) && Math::BitwiseEqual(m_DamageThreshold, other.m_DamageThreshold) && static_cast<u64>(m_ChunkMesh) == static_cast<u64>(other.m_ChunkMesh) && m_ChunkCount == other.m_ChunkCount && Math::BitwiseEqual(m_ChunkScale, other.m_ChunkScale) && Math::BitwiseEqual(m_ChunkMass, other.m_ChunkMass) && Math::BitwiseEqual(m_ExplosionImpulse, other.m_ExplosionImpulse) && Math::BitwiseEqual(m_DebrisLifetime, other.m_DebrisLifetime) && m_BreakOnJointBreak == other.m_BreakOnJointBreak && m_DestroyOnBreak == other.m_DestroyOnBreak;
        }
    };

    // Runtime marker on a spawned debris piece (issue #459). Never authored — the
    // DestructibleSystem adds it to every chunk it spawns and uses it to age the
    // piece out and enforce the global budget. All-trivial so it round-trips
    // through scene YAML harmlessly (authored scenes never contain debris);
    // excluded from save-games (transient eye-candy — see kComponentsNotInSaveGame).
    struct DebrisComponent
    {
        // Seconds remaining before this piece is cleaned up.
        f32 m_RemainingLifetime = 6.0f;
        // Authored lifetime at spawn (for fade math / diagnostics).
        f32 m_TotalLifetime = 6.0f;
        // Monotonic age since spawn; the budget evictor drops the oldest first.
        f32 m_Age = 0.0f;

        DebrisComponent() = default;
        DebrisComponent(const DebrisComponent&) = default;

        auto operator==(const DebrisComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };

    // Where a structural piece is in the collapse sequence (issue #786). Runtime
    // only — an authored scene always starts every piece Stable.
    enum class StructuralState : u8
    {
        // Standing, with a support path to an anchor.
        Stable = 0,
        // The solver found no support path. Condemned, but still standing (and
        // still supporting its neighbours) until m_StateTimer runs out — that
        // delay is what turns a simultaneous drop into a progressive crumble.
        Detaching = 1,
        // Cut loose from the structure: it no longer supports anything, and its
        // rigidbody (if it has one) has been switched to Dynamic so it topples.
        Falling = 2,
        // Done — handed to the DestructibleComponent break path, or left falling
        // because m_ShatterOnCollapse is false. Never re-enters the graph.
        Collapsed = 3
    };

    // A piece of a destructible structure (issue #786). Pieces carrying this form
    // a support graph — derived from collider adjacency, not authored, see
    // docs/adr/0021 — and a piece with no path through that graph to an m_Anchor
    // piece loses integrity and comes down. That is what makes a wall crumble
    // progressively instead of each block shattering in isolation.
    //
    // Composes with, and does not replace, DestructibleComponent: this decides
    // WHICH pieces come down, the DestructibleComponent on the same entity decides
    // what a piece turns into when it does (the #459 debris path and its global
    // live-debris budget). A piece with no DestructibleComponent detaches and
    // falls but never shatters.
    //
    // All-trivial, so scene YAML round-trips automatically; the runtime collapse
    // state is Skip'd out of scene YAML but IS persisted in save-games (a
    // half-collapsed structure must reload half-collapsed).
    struct StructuralNodeComponent
    {
        // Ground/anchor piece: the support flood starts here and this piece never
        // collapses. Every structure needs at least one, or the whole thing comes
        // down on the first break (the solver warns when it finds an island with
        // none).
        OLO_PROPERTY()
        bool m_Anchor = false;

        // Extra distance (metres) added to this piece's bounds when testing which
        // pieces it touches. Authored structures rarely sit exactly flush; this is
        // the slack that keeps a 1 mm gap from severing the graph.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_ContactMargin = 0.05f;

        // How far load may travel SIDEWAYS along a bonded course before it has to
        // find something underneath it again. 0 = no cantilever at all: a piece
        // must sit on something. 3 = a piece may be up to three same-course steps
        // from the nearest piece that is itself vertically supported.
        //
        // Without this limit a bonded row transfers load indefinitely, so a wall
        // that still has ONE base block standing never partially collapses — it
        // is intact until it is entirely unsupported, which is not what a wall
        // does. This is the knob that turns the flood into a structural-integrity
        // model rather than a connectivity model.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0, Max = 64)
        u32 m_MaxLateralSpan = 3;

        // Seconds between losing support and actually detaching, multiplied by the
        // piece's hop distance from the break. This is the knob that spreads a
        // collapse over time; 0 drops the whole unsupported set on one tick.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 60.0f)
        f32 m_CollapseDelay = 0.12f;

        // Seconds a detached piece falls as a whole rigidbody before it shatters.
        // Only has an effect when the piece has a rigidbody to switch to Dynamic;
        // a body-less piece shatters as soon as it detaches.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 60.0f)
        f32 m_FallDuration = 1.25f;

        // Shatter into debris at the end of the fall (needs a DestructibleComponent
        // on the same entity). False = the piece just keeps falling as one body.
        OLO_PROPERTY()
        bool m_ShatterOnCollapse = true;

        // Runtime: collapse state machine. Persisted in save-games, never in scene
        // YAML (an authored scene is always intact).
        OLO_SERIALIZE(Skip)
        StructuralState m_State = StructuralState::Stable;

        // Runtime: seconds left in the current state (the Detaching delay, then the
        // Falling duration).
        OLO_SERIALIZE(Skip)
        f32 m_StateTimer = 0.0f;

        // Runtime: hop distance from the break that condemned this piece, at the
        // moment it was condemned. Staggers the collapse and is worth reading in
        // the inspector when a structure comes down in the wrong order.
        OLO_SERIALIZE(Skip)
        u32 m_CollapseHops = 0;

        StructuralNodeComponent() = default;
        StructuralNodeComponent(const StructuralNodeComponent&) = default;

        // Compare AUTHORED fields only, field-by-field (the DestructibleComponent
        // pattern). Excludes m_State / m_StateTimer / m_CollapseHops so a play-mode
        // enter/exit is not seen as an authored change, and avoids a whole-struct
        // BitwiseEqual that would compare indeterminate padding bytes.
        auto operator==(const StructuralNodeComponent& other) const -> bool
        {
            return m_Anchor == other.m_Anchor && Math::BitwiseEqual(m_ContactMargin, other.m_ContactMargin) && m_MaxLateralSpan == other.m_MaxLateralSpan && Math::BitwiseEqual(m_CollapseDelay, other.m_CollapseDelay) && Math::BitwiseEqual(m_FallDuration, other.m_FallDuration) && m_ShatterOnCollapse == other.m_ShatterOnCollapse;
        }
    };

    // Which axle(s) the engine drives (issue #438). Selects how
    // JoltScene::CreateVehicle builds the WheeledVehicleController's differential
    // list from the standard 0=FL, 1=FR, 2=RL, 3=RR wheel layout:
    //   RearWheelDrive  — ONE differential across the rear axle (wheels 2/3) at
    //                     full engine torque. The original jeep, and the default.
    //   FrontWheelDrive — ONE differential across the front axle (wheels 0/1);
    //                     those wheels then both steer AND drive, which Jolt
    //                     supports directly.
    //   AllWheelDrive   — TWO differentials (front then rear) splitting the
    //                     engine torque by VehicleComponent::m_FrontTorqueSplit,
    //                     with m_CenterLimitedSlipRatio acting as the centre diff.
    enum class VehicleDriveMode : i32
    {
        RearWheelDrive = 0,
        FrontWheelDrive = 1,
        AllWheelDrive = 2
    };

    // A wheeled vehicle (issue #308) backed by Jolt's VehicleConstraint +
    // WheeledVehicleController. MVP slice: the chassis IS this entity's
    // Rigidbody3DComponent (which must be Dynamic to be driven). JoltScene builds
    // a standard four-wheel car around the chassis at runtime start — two
    // steerable front wheels + two rear (driven) wheels, laid out symmetrically
    // from the geometry below, all in the body's LOCAL space (meters). The Jolt
    // forward axis is local +Z and up is local +Y. The constraint is created in a
    // pass after every rigidbody exists (mirrors PhysicsJoint3DComponent) and torn
    // down at physics stop; it is registered as a Jolt step listener so the wheel
    // collision + suspension run each physics tick. Driver input
    // (m_ThrottleInput / m_SteerInput / m_BrakeInput) is read each step — leave it
    // at 0 for a car that just settles on its suspension, or drive it from a
    // script. A keyboard hookup and a designer-tunable wheel array are follow-ups;
    // Ragdolls (the other half of #308) remain open.
    struct VehicleComponent
    {
        // --- Wheel layout, in the chassis body's local space (meters) ---
        // Half the track width. The chassis is +Z-forward and +Y-up, so its
        // right-hand side is forward x up == local -X (see Scene/EntityFacing.h):
        // the LEFT wheels sit at +this and the RIGHT wheels at -this. Naming
        // those the other way round is what made m_LeftRightSplit feed the wrong
        // pair before issue #897.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1.0e-3f, Max = 100.0f)
        f32 m_HalfTrackWidth = 0.9f;
        // Forward offset of the front axle and backward offset of the rear axle
        // along local Z (Jolt's vehicle forward). Both authored positive.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1.0e-3f, Max = 100.0f)
        f32 m_FrontAxleOffset = 1.25f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1.0e-3f, Max = 100.0f)
        f32 m_RearAxleOffset = 1.25f;
        // Height (local Y) of the suspension attachment point relative to the body
        // origin. Usually negative so the wheels hang below the chassis.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -100.0f, Max = 100.0f)
        f32 m_WheelAttachmentHeight = -0.4f;

        // --- Wheel + suspension ---
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1.0e-3f, Max = 100.0f)
        f32 m_WheelRadius = 0.35f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1.0e-3f, Max = 100.0f)
        f32 m_WheelWidth = 0.25f;
        // Suspension travel relative to the attachment point: min = max raised,
        // max = max droop. Jolt requires 0 <= min <= max.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_SuspensionMinLength = 0.3f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_SuspensionMaxLength = 0.5f;
        // Suspension spring (Jolt ESpringMode::FrequencyAndDamping). Frequency in
        // Hz (> 0); damping is the ratio (0 = undamped/bouncy, 1 = critical).
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1.0e-3f, Max = 1000.0f)
        f32 m_SuspensionFrequency = 1.5f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_SuspensionDamping = 0.5f;

        // --- Drivetrain ---
        // Peak engine torque (N·m), delivered through the differential(s) that
        // m_DriveMode selects.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0e9f)
        f32 m_MaxEngineTorque = 500.0f;
        // Max steering angle of the front wheels (degrees), reached at |steer| = 1.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 180.0f)
        f32 m_MaxSteerAngleDeg = 30.0f;
        // Brake torque (N·m) applied to every wheel at full m_BrakeInput.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0e9f)
        f32 m_MaxBrakeTorque = 1500.0f;

        // --- Differentials (issue #438) ---
        // Which axle(s) the engine drives. The RearWheelDrive default reproduces
        // the original single-rear-differential jeep bit-for-bit; the other two
        // modes rebuild the differential list in JoltScene::CreateVehicle.
        // Reject, NOT Clamp: an out-of-range value must fall back to the
        // RearWheelDrive default, matching SaveGameComponentSerializer and
        // JoltScene::CreateVehicle, which both map anything that isn't
        // FrontWheelDrive/AllWheelDrive to RearWheelDrive. Clamping instead
        // saturates a corrupt `7` to 2 = AllWheelDrive — a DIFFERENT VALID mode
        // — so the same corrupt scene and save-game would have driven different
        // axles.
        OLO_PROPERTY(Name = "DriveMode", Type = "int", Get = "static_cast<int>(comp.m_DriveMode)", Set = "comp.m_DriveMode = static_cast<VehicleDriveMode>({v})")
        OLO_SERIALIZE(Reject, Min = 0, Max = 2)
        VehicleDriveMode m_DriveMode = VehicleDriveMode::RearWheelDrive;
        // AllWheelDrive ONLY: fraction of engine torque sent to the FRONT
        // differential; the rear gets the remaining (1 - this). 0.5 = even split,
        // 0 = fully rear-biased, 1 = fully front-biased. Ignored by RWD/FWD,
        // which run a single differential at the full engine torque.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_FrontTorqueSplit = 0.5f;
        // Per-differential left/right torque bias, applied to every differential
        // (Jolt VehicleDifferentialSettings::mLeftRightSplit): 0 = all torque to
        // the left wheel, 0.5 = even, 1 = all to the right.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_LeftRightSplit = 0.5f;
        // Limited-slip ratio WITHIN each differential: once the faster wheel
        // exceeds this multiple of the slower one's speed, all torque is handed
        // to the slower wheel. Just above 1 = effectively locked (a spinning
        // wheel gets nothing), large = an open differential.
        // Jolt asserts this is > 1 STRICTLY, so the clamp floor is 1.001, not 1.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1.001f, Max = 1.0e6f)
        f32 m_LimitedSlipRatio = 1.4f;
        // Limited-slip ratio BETWEEN differentials — the centre diff. Only
        // meaningful in AllWheelDrive, where it stops an axle with a spinning
        // wheel stealing the torque from the axle that still has grip. Same
        // locked/open convention, and the same strict > 1 requirement.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1.001f, Max = 1.0e6f)
        f32 m_CenterLimitedSlipRatio = 1.4f;
        // Gear ratio between the gearbox output and the wheels
        // (VehicleDifferentialSettings::mDifferentialRatio). Higher = more wheel
        // torque and a lower top speed.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 100.0f)
        f32 m_DifferentialRatio = 3.42f;

        // --- Live driver input (sanitized + read each physics step) ---
        // Throttle in [-1, 1] (negative drives in reverse for the auto
        // transmission), steer-right in [-1, 1] (1 = full right), brake in [0, 1].
        // Default 0 = a parked car that just settles on its suspension. Scripts
        // (or a future keyboard hookup) set these to drive it.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1.0f, Max = 1.0f)
        f32 m_ThrottleInput = 0.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1.0f, Max = 1.0f)
        f32 m_SteerInput = 0.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_BrakeInput = 0.0f;

        // Storage for runtime — non-zero once the Jolt VehicleConstraint has been
        // created (mirrors PhysicsJoint3DComponent::m_RuntimeConstraintToken).
        // Excluded from authored-state equality so play-mode enter/exit isn't seen
        // as a change; cleared back to 0 when the vehicle is destroyed. Skipped by
        // the generated scene serializer (it reloads at its 0 default).
        OLO_SERIALIZE(Skip)
        u64 m_RuntimeVehicleToken = 0;

        VehicleComponent() = default;
        VehicleComponent(const VehicleComponent&) = default;

        // m_RuntimeVehicleToken is excluded (runtime-only), so compare authored
        // fields explicitly rather than via a whole-struct Math::BitwiseEqual.
        auto operator==(const VehicleComponent& other) const -> bool
        {
            return Math::BitwiseEqual(m_HalfTrackWidth, other.m_HalfTrackWidth) && Math::BitwiseEqual(m_FrontAxleOffset, other.m_FrontAxleOffset) && Math::BitwiseEqual(m_RearAxleOffset, other.m_RearAxleOffset) && Math::BitwiseEqual(m_WheelAttachmentHeight, other.m_WheelAttachmentHeight) && Math::BitwiseEqual(m_WheelRadius, other.m_WheelRadius) && Math::BitwiseEqual(m_WheelWidth, other.m_WheelWidth) && Math::BitwiseEqual(m_SuspensionMinLength, other.m_SuspensionMinLength) && Math::BitwiseEqual(m_SuspensionMaxLength, other.m_SuspensionMaxLength) && Math::BitwiseEqual(m_SuspensionFrequency, other.m_SuspensionFrequency) && Math::BitwiseEqual(m_SuspensionDamping, other.m_SuspensionDamping) && Math::BitwiseEqual(m_MaxEngineTorque, other.m_MaxEngineTorque) && Math::BitwiseEqual(m_MaxSteerAngleDeg, other.m_MaxSteerAngleDeg) && Math::BitwiseEqual(m_MaxBrakeTorque, other.m_MaxBrakeTorque) && m_DriveMode == other.m_DriveMode && Math::BitwiseEqual(m_FrontTorqueSplit, other.m_FrontTorqueSplit) && Math::BitwiseEqual(m_LeftRightSplit, other.m_LeftRightSplit) && Math::BitwiseEqual(m_LimitedSlipRatio, other.m_LimitedSlipRatio) && Math::BitwiseEqual(m_CenterLimitedSlipRatio, other.m_CenterLimitedSlipRatio) && Math::BitwiseEqual(m_DifferentialRatio, other.m_DifferentialRatio) && Math::BitwiseEqual(m_ThrottleInput, other.m_ThrottleInput) && Math::BitwiseEqual(m_SteerInput, other.m_SteerInput) && Math::BitwiseEqual(m_BrakeInput, other.m_BrakeInput);
        }
    };

    // ── Boat (issue #438) ────────────────────────────────────────────────
    //
    // A boat that DRIVES, layered on top of the existing BuoyancyComponent /
    // BuoyancySystem rather than replacing it: buoyancy keeps owning the
    // vertical behaviour (Archimedes + the self-righting torque from its corner
    // probes), and this component adds the horizontal half — propeller thrust,
    // a speed-dependent rudder, and the hull hydrodynamics that make a hull
    // TRACK instead of sliding sideways like a crate on ice.
    //
    // Requirements on the entity: a *dynamic* Rigidbody3DComponent (the hull)
    // and, in practice, a BuoyancyComponent + a WaterComponent surface to float
    // on. Unlike VehicleComponent this uses NO Jolt constraint — BoatSystem
    // applies plain AddForce/AddTorque on the hull body each tick, queued before
    // the physics step (same contract as BuoyancySystem).
    //
    // Everything is gated on immersion, sampled from the same water surface
    // buoyancy floats the hull on (Physics3D/WaterProbe): a propeller lifted
    // clear of a wave trough produces no thrust, and a boat dropped on land
    // just sits there.
    //
    // Axis convention matches VehicleComponent / Jolt: local +Z is forward,
    // +Y is up, and starboard is forward x up == local -X (+X is the PORT
    // beam). See Scene/EntityFacing.h — issue #897 fixed a rudder that had this
    // the other way round.
    struct BoatComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;

        // --- Propulsion ---
        // Thrust (N) at |m_ThrottleInput| = 1 with the propeller fully immersed.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0e9f)
        f32 m_MaxThrust = 6000.0f;
        // Where the propeller pushes, in hull local space (metres). The default
        // sits it behind and below the origin — a stern drive. Applying thrust
        // off-centre is deliberate: it is what gives a boat its bow-up attitude
        // under power and lets the hull pivot around the thrust line.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        f32 m_ThrustOffsetZ = -2.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        f32 m_ThrustOffsetY = -0.3f;

        // --- Rudder ---
        // Yaw torque (N·m) at |m_SteerInput| = 1 and full rudder authority. This
        // is an ABSOLUTE torque, so the turn rate it produces falls off with the
        // hull's yaw inertia — scale it with the boat. The default suits a
        // ~2 tonne launch; a ship needs an order of magnitude more.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0e9f)
        f32 m_MaxRudderTorque = 4000.0f;
        // Forward speed (m/s) at which the rudder reaches full authority. Below
        // it authority scales linearly, so a stationary boat cannot spin on the
        // spot — a rudder only works when water flows past it. Moving astern the
        // authority goes negative, which reverses the rudder exactly like a real
        // boat backing up.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 1000.0f)
        f32 m_RudderAuthoritySpeed = 4.0f;

        // --- Hull hydrodynamics ---
        // Per-second decay rates (mass-scaled inside the system, so they are
        // mass-independent tunables — the same convention BuoyancyComponent's
        // drag uses). Lateral drag is the keel/hull resisting sideways slip and
        // is what makes the boat TRACK through a turn; without it the hull just
        // drifts broadside. Yaw drag stops the turn continuing forever.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_LateralDrag = 3.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_ForwardDrag = 0.3f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_YawDrag = 2.0f;

        // Metres of water over a point before it counts as fully immersed. Ramps
        // thrust / rudder / hull drag in smoothly so a boat crossing wave crests
        // doesn't chatter between full power and none. The default matches the
        // default drive depth, so a boat floating with its origin at the
        // waterline makes full thrust; raise it for a drive that should lose
        // bite the moment the stern lifts.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.001f, Max = 100.0f)
        f32 m_ImmersionDepth = 0.3f;

        // --- Live driver input (sanitized + read each physics step) ---
        // Throttle in [-1, 1] (negative = astern), steer in [-1, 1] (1 = full
        // starboard, i.e. the bow swings toward local -X). Default 0 = a boat
        // that just floats.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1.0f, Max = 1.0f)
        f32 m_ThrottleInput = 0.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1.0f, Max = 1.0f)
        f32 m_SteerInput = 0.0f;

        BoatComponent() = default;
        BoatComponent(const BoatComponent&) = default;

        // Compare the serialized fields explicitly rather than via a whole-struct
        // Math::BitwiseEqual: the bool-then-f32 layout leaves padding bytes whose
        // contents are indeterminate, so a whole-struct compare can report two
        // logically identical components as different — which in the editor shows
        // up as SceneHierarchyPanel's equality tier recording phantom undo steps.
        auto operator==(const BoatComponent& other) const -> bool
        {
            return m_Enabled == other.m_Enabled &&
                   Math::BitwiseEqual(m_MaxThrust, other.m_MaxThrust) &&
                   Math::BitwiseEqual(m_ThrustOffsetZ, other.m_ThrustOffsetZ) &&
                   Math::BitwiseEqual(m_ThrustOffsetY, other.m_ThrustOffsetY) &&
                   Math::BitwiseEqual(m_MaxRudderTorque, other.m_MaxRudderTorque) &&
                   Math::BitwiseEqual(m_RudderAuthoritySpeed, other.m_RudderAuthoritySpeed) &&
                   Math::BitwiseEqual(m_LateralDrag, other.m_LateralDrag) &&
                   Math::BitwiseEqual(m_ForwardDrag, other.m_ForwardDrag) &&
                   Math::BitwiseEqual(m_YawDrag, other.m_YawDrag) &&
                   Math::BitwiseEqual(m_ImmersionDepth, other.m_ImmersionDepth) &&
                   Math::BitwiseEqual(m_ThrottleInput, other.m_ThrottleInput) &&
                   Math::BitwiseEqual(m_SteerInput, other.m_SteerInput);
        }
    };

    // ── Sail (issue #899) ────────────────────────────────────────────────
    //
    // A wind-driven aerofoil that sits ALONGSIDE BoatComponent rather than
    // inside it, and the split is deliberate: BoatComponent owns the medium the
    // hull is in (water — propeller, rudder, keel), SailComponent owns the
    // medium the rig is in (air). A boat can carry either, or both — Drift
    // carries both, with the engine demoted to an auxiliary.
    //
    // The model is a FLAT PLATE, which is what a square sail on a low-poly
    // pirate rig actually is:
    //
    //   * apparent wind = true wind (Scene::GetWindSettings through
    //     WindSystem::GetWindAtPoint, sampled at the centre of effort) minus the
    //     hull's own horizontal velocity. Sailing downwind therefore reduces the
    //     wind the sail sees, which is what stops a boat outrunning the breeze;
    //   * the yard braces about the mast to m_YardAngle. Under m_AutoTrim the
    //     system solves for the brace that maximises FORWARD drive in closed
    //     form; otherwise m_TrimInput drives it. Either way it slews at
    //     m_TrimRateDeg rather than snapping, so a tack reads as a manoeuvre.
    //   * the force is normal to the sail, magnitude
    //     q * area * m_MaxNormalCoefficient * (cosine of the angle between the
    //     apparent wind and the sail normal), applied at the centre of effort.
    //     Edge-on to the wind that is zero — the sail luffs; broadside it is the
    //     maximum.
    //
    // Two behaviours fall out of that rather than being scripted, and they are
    // the point of the whole component:
    //
    //   * THERE IS NO SAILING DEAD UPWIND. With the wind on the bow the drive
    //     term goes to zero however the yard is braced, and m_MaxYardAngleDeg
    //     decides how close the boat can point — 45 deg of brace on a square rig
    //     puts the no-go zone at roughly 55-60 deg either side of the wind,
    //     which is about what a square rigger managed. Getting anywhere upwind
    //     means tacking.
    //   * HEEL IS REAL. The force is applied m_CentreOfEffortY metres above the
    //     hull origin, so its lateral part torques the body over exactly as wind
    //     pressure does, against BuoyancyComponent's righting moment. That
    //     replaces Drift's script-side roll fake, which existed because
    //     BoatSystem applies hull drag at the centre of mass and so cannot heel
    //     the body at all. m_CentreOfEffortZ likewise gives free weather helm
    //     when the rig sits aft of the centre of mass.
    //
    // Axis convention is Jolt's, shared with BoatComponent / AircraftComponent:
    // local +Z is the bow, +Y is up, and STARBOARD is local -X (forward x up).
    // See Scene/EntityFacing.h; issue #897 is what that sentence cost.
    struct SailComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;

        // --- Rig ---
        // The rig's TOTAL effective sail area (m^2), not the area of whichever
        // single sail the model happens to draw. A boat carries headsails,
        // staysails and topsails no low-poly mesh shows, and it is the total
        // that decides how hard the wind pushes — so tune this against the
        // hull's mass and drag, not against the mesh.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100000.0f)
        f32 m_SailArea = 38.0f;
        // Air density (kg/m^3). Sea-level ISA by default.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_AirDensity = 1.225f;
        // Peak normal-force coefficient, reached with the sail broadside to the
        // apparent wind. A fully separated flat plate is ~2.0; a real sail with
        // some camber is quoted between 1.2 and 1.8. This is the single knob for
        // "how powerful is the rig" once the area is set honestly.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_MaxNormalCoefficient = 1.5f;
        // How far the yard can be braced round from square (degrees). This is
        // the number that decides how close to the wind the boat can point: a
        // square rig braces ~45 deg and cannot lay better than ~55-60 deg off
        // the true wind; a fore-and-aft rig swings its boom much further and
        // points higher. Author the RIG here, not the desired no-go angle.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 90.0f)
        f32 m_MaxYardAngleDeg = 45.0f;
        // Slew rate of the yard (degrees/second). The yard has mass and the crew
        // have arms: snapping to the solved angle every tick reads as the sail
        // being a UI readout rather than a thing being hauled round.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 3600.0f)
        f32 m_TrimRateDeg = 35.0f;

        // --- Centre of effort, in hull local space (metres) ---
        // Where the sail force is applied. The HEIGHT is what produces heel, so
        // it is not a cosmetic offset: put it at the geometric centre of the
        // rig, roughly mid-sail. The Z offset relative to the centre of mass
        // decides the helm balance — a rig aft of the CoM gives weather helm
        // (the bow rounds up into the wind when the sail is loaded), which is
        // both realistic and what makes a boat feel like it wants something.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        f32 m_CentreOfEffortY = 2.6f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        f32 m_CentreOfEffortZ = -0.36f;

        // --- Live driver input (sanitized + read each physics step) ---
        // Auto-trim solves the yard angle that maximises forward drive. Turn it
        // off and m_TrimInput drives the yard directly, which is the skill
        // mechanic: a badly trimmed sail is genuinely slower.
        OLO_PROPERTY()
        bool m_AutoTrim = true;
        // Manual yard angle as a fraction of m_MaxYardAngleDeg, in [-1, 1],
        // carrying the same sign as m_YardAngle below — so POSITIVE is the trim
        // for wind on the STARBOARD side. Ignored while m_AutoTrim.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1.0f, Max = 1.0f)
        f32 m_TrimInput = 0.0f;
        // How much sail is set, in [0, 1]. 1 = everything drawing, 0 = bare
        // poles. This is reefing: it scales the effective area, which is how a
        // real boat depowers in a blow instead of lying on its ear.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_SailSetInput = 1.0f;

        // --- Runtime outputs (written by SailSystem every physics step) ------
        // NOT serialized and NOT part of operator==: they change every tick, so
        // including them would both bloat a save and make SceneHierarchyPanel's
        // equality tier record a phantom undo step per frame.

        // The yard's brace, as a signed rotation about the hull's +Y in RADIANS.
        // This is the value a script copies straight onto the sail mesh entity's
        // Y rotation, and it is what makes the sail visibly trim.
        //
        // POSITIVE SWINGS THE STARBOARD YARDARM FORWARD (and the port yardarm
        // aft), which is the trim for wind coming from the STARBOARD side —
        // matching the sign of m_ApparentWindAngle below. Do not reach for a
        // "braced to port/starboard" reading of the sign: a square yard has two
        // ends and naming it by one of them is how a mirrored convention gets
        // written down and believed (issue #897 is the same mistake on the
        // rudder). The invariant that IS safe to reason from is that the sail's
        // NORMAL always tilts to leeward: n = cos(yard)*forward + sin(yard)*port.
        OLO_SERIALIZE(Skip)
        f32 m_YardAngle = 0.0f;
        // Apparent wind at the centre of effort: speed in m/s, and the bearing
        // the wind is coming FROM relative to the bow in radians — 0 is dead
        // ahead (in irons), +/-pi is a dead run, POSITIVE means the wind is on
        // the starboard side.
        OLO_SERIALIZE(Skip)
        f32 m_ApparentWindSpeed = 0.0f;
        OLO_SERIALIZE(Skip)
        f32 m_ApparentWindAngle = 0.0f;
        // This step's sail force resolved onto the hull's horizontal axes (N).
        // Drive is along the bow; heel force is along the STARBOARD beam, so a
        // positive value pushes the boat — and heels it — to starboard.
        OLO_SERIALIZE(Skip)
        f32 m_DriveForce = 0.0f;
        OLO_SERIALIZE(Skip)
        f32 m_HeelForce = 0.0f;
        // The sail is not driving: too close to the wind, no wind, or no sail
        // set. Scripts use it for the "you are in irons" cue.
        OLO_SERIALIZE(Skip)
        bool m_Luffing = true;

        SailComponent() = default;
        SailComponent(const SailComponent&) = default;

        // Authored fields only — see the runtime-outputs note above. Compared
        // field by field rather than with a whole-struct Math::BitwiseEqual, for
        // the same padding reason BoatComponent documents.
        auto operator==(const SailComponent& other) const -> bool
        {
            return m_Enabled == other.m_Enabled &&
                   Math::BitwiseEqual(m_SailArea, other.m_SailArea) &&
                   Math::BitwiseEqual(m_AirDensity, other.m_AirDensity) &&
                   Math::BitwiseEqual(m_MaxNormalCoefficient, other.m_MaxNormalCoefficient) &&
                   Math::BitwiseEqual(m_MaxYardAngleDeg, other.m_MaxYardAngleDeg) &&
                   Math::BitwiseEqual(m_TrimRateDeg, other.m_TrimRateDeg) &&
                   Math::BitwiseEqual(m_CentreOfEffortY, other.m_CentreOfEffortY) &&
                   Math::BitwiseEqual(m_CentreOfEffortZ, other.m_CentreOfEffortZ) &&
                   m_AutoTrim == other.m_AutoTrim &&
                   Math::BitwiseEqual(m_TrimInput, other.m_TrimInput) &&
                   Math::BitwiseEqual(m_SailSetInput, other.m_SailSetInput);
        }
    };

    // ── Discovery loop (issue #881) ──────────────────────────────────────
    //
    // A generic "explore and find things" loop: DiscoverableComponent marks
    // a landmark entity (an island, a ruin, ...); DiscoveredSetComponent —
    // placed on the discovering actor (the boat) — tracks which
    // DiscoverableComponent entities it has visited, by UUID. A landing
    // trigger is an ordinary Rigidbody3DComponent{m_IsTrigger=true} +
    // BoxCollider3DComponent on the SAME entity as DiscoverableComponent.
    // DiscoverySystem (Scene::UpdateDiscovery) polls the physics scene's
    // active contact pairs each tick for a (DiscoveredSetComponent,
    // DiscoverableComponent-trigger) pair and records a visit the first time
    // it sees one — inserting an already-present UUID is a no-op, which is
    // what keeps re-landing from double-counting.
    //
    // DiscoveryObjectiveMarkerComponent / DiscoveryReadoutComponent are
    // empty tags identifying which UI entities the system should drive: the
    // world-anchored marker (paired with UIWorldAnchorComponent) and the
    // "Discovered N of M" readout (paired with UITextComponent). Scenes
    // opt a UI entity in by adding the tag rather than the system hard-
    // coding an entity name.
    struct DiscoverableComponent
    {
        OLO_PROPERTY(Name = "DisplayName", Type = "string")
        std::string m_DisplayName;

        DiscoverableComponent() = default;
        DiscoverableComponent(const DiscoverableComponent&) = default;

        auto operator==(const DiscoverableComponent&) const -> bool = default;
    };

    // Every field is runtime-populated by DiscoverySystem (never hand-authored)
    // and the inspector shows it read-only. It still carries an operator== so
    // DrawComponent gives it an undo tier (#1412): a landing during Play cannot
    // push a phantom undo entry, because the editor binds no command history
    // while playing or simulating, and nothing writes the set in Edit mode.
    struct DiscoveredSetComponent
    {
        TArray<UUID> m_Discovered;

        DiscoveredSetComponent() = default;
        DiscoveredSetComponent(const DiscoveredSetComponent&) = default;

        // Manual operator== — UUID's implicit u64 conversion makes a defaulted
        // one ambiguous (C2666). Compare via u64 explicitly.
        auto operator==(const DiscoveredSetComponent& other) const -> bool
        {
            return m_Discovered.Num() == other.m_Discovered.Num() &&
                   std::equal(m_Discovered.begin(), m_Discovered.end(), other.m_Discovered.begin(),
                              [](const UUID& a, const UUID& b)
                              { return static_cast<u64>(a) == static_cast<u64>(b); });
        }
    };

    struct DiscoveryObjectiveMarkerComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;

        DiscoveryObjectiveMarkerComponent() = default;
        DiscoveryObjectiveMarkerComponent(const DiscoveryObjectiveMarkerComponent&) = default;

        auto operator==(const DiscoveryObjectiveMarkerComponent&) const -> bool = default;
    };

    struct DiscoveryReadoutComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;

        DiscoveryReadoutComponent() = default;
        DiscoveryReadoutComponent(const DiscoveryReadoutComponent&) = default;

        auto operator==(const DiscoveryReadoutComponent&) const -> bool = default;
    };

    // ── Aircraft (issue #438) ────────────────────────────────────────────
    //
    // A force-based fixed-wing flight model. Like BoatComponent this uses NO
    // Jolt constraint — AircraftSystem applies AddForce/AddTorque on the
    // entity's *dynamic* Rigidbody3DComponent each tick, queued before the
    // physics step, so it composes with ordinary collision (an aircraft still
    // hits terrain).
    //
    // Per tick the system computes, from the body's own velocity:
    //   * thrust along local +Z scaled by m_ThrottleInput,
    //   * lift perpendicular to the airflow, ~ airspeed² × wing area × Cl(AoA),
    //     with a post-stall falloff so pulling too hard actually stalls,
    //   * drag along the airflow, Cd = Cd0 + k·Cl² (induced drag),
    //   * control-surface torques for pitch / roll / yaw, scaled by airspeed
    //     (controls go slack at low speed, exactly like the real thing),
    //   * rate damping plus a weathervane term that pulls the nose toward the
    //     relative wind — together these are what make it FLYABLE rather than
    //     an oscillator. See the tuning note on m_WeathervaneStrength.
    //
    // Axis convention matches VehicleComponent / Jolt: local +Z is forward
    // (nose), +Y is up, and the STARBOARD wing is forward x up == local -X
    // (+X is the port wing). See Scene/EntityFacing.h — issue #897 fixed roll
    // and yaw inputs that were signed off the opposite reading.
    struct AircraftComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;

        // --- Propulsion ---
        // Thrust (N) along the nose at m_ThrottleInput = 1. The default suits a
        // ~1000 kg light airframe: enough to cruise near half throttle and climb
        // at full, without the thrust-to-weight of a fighter.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0e9f)
        f32 m_MaxThrust = 4000.0f;

        // --- Wing / lift ---
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 10000.0f)
        f32 m_WingArea = 16.0f; ///< m^2 of lifting surface
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_AirDensity = 1.225f; ///< kg/m^3 (sea level); lower it for thin-air / high-altitude feel
        // Lift-curve slope dCl/dAlpha per RADIAN. Thin-airfoil theory gives 2*pi
        // (~6.28); real finite wings sit below it.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_LiftSlope = 5.0f;
        // Cl at zero angle of attack (wing camber + incidence).
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -10.0f, Max = 10.0f)
        f32 m_ZeroLiftCoefficient = 0.2f;
        // Angle of attack (degrees) past which the wing stalls: lift falls off
        // linearly to zero over the SAME angle again, so at 2x the stall angle
        // the wing produces nothing.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.1f, Max = 90.0f)
        f32 m_StallAngleDeg = 15.0f;

        // --- Drag ---
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_DragCoefficient = 0.03f; ///< Cd0, the parasitic drag of the airframe
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_InducedDragFactor = 0.05f; ///< k in Cd = Cd0 + k*Cl^2 (the price of lift)

        // --- Control surfaces ---
        // Peak torque (N·m) per axis at full deflection and full authority.
        // ABSOLUTE torques, so the rotation rate each produces depends on the
        // airframe's inertia — scale them with the aircraft. The defaults are
        // tuned for the ~1000 kg / 16 m² airframe the rest of these defaults
        // describe, giving roughly 4-5 g at full back-stick and ~115 deg/s of
        // roll: brisk, but not the 8 g / 470 deg/s a naive round number lands on.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0e9f)
        f32 m_PitchTorque = 10000.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0e9f)
        f32 m_RollTorque = 6000.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0e9f)
        f32 m_YawTorque = 4000.0f;
        // Airspeed (m/s) at which the control surfaces reach full authority.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 10000.0f)
        f32 m_ControlAuthoritySpeed = 40.0f;

        // --- Stability ---
        // Per-axis angular rate damping (per second, mass-scaled inside the
        // system like the boat/buoyancy drags). These absorb control inputs and
        // gusts; too low and the airframe wallows, too high and it feels nailed.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_PitchDamping = 4.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_RollDamping = 3.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_YawDamping = 4.0f;
        // Static (weathercock) stability: the tail's tendency to swing the nose
        // onto the relative wind, scaled by dynamic pressure × wing area. Rate
        // damping alone only SLOWS a divergence — this is the term that actually
        // returns the aircraft to trim, so 0 gives a neutrally-stable airframe
        // that must be flown continuously. It produces no roll torque (the axis
        // is always perpendicular to the nose), so it cannot fight the ailerons.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_WeathervaneStrength = 1.5f;

        // --- Landing gear (issue #438 follow-up) ---
        //
        // OFF by default, so an aircraft authored before this existed is
        // unchanged. Turn it on and AircraftSystem holds the airframe up on three
        // sprung, ray-cast legs instead of letting the fuselage collider lie flat
        // on the ground — which is what makes a takeoff ROTATION possible at all.
        //
        // The reason this is a component feature and not "just add more elevator":
        // a fuselage box resting on the ground pivots about its REAR EDGE, so the
        // weight moment the elevator has to beat is m·g·(half the length) —
        // ~29 kN·m for a 1 t, 6 m airframe, against an elevator worth ~2 kN·m. A
        // real aircraft rotates easily because its main gear sits just BEHIND the
        // centre of mass, cutting that arm to a few tens of centimetres. So the
        // fix is to put the pivot in the right place, which is exactly what
        // m_MainGearOffsetZ does.
        OLO_PROPERTY()
        bool m_HasLandingGear = false;
        // Main gear: just AFT of the centre of mass (small negative Z) so the
        // aircraft is nose-heavy on the ground and tips forward onto the nose
        // wheel, but pivots about the mains under back-stick. The closer to 0,
        // the easier it rotates — and the twitchier it is on the ground.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        f32 m_MainGearOffsetZ = -0.6f;
        // Half-track of the main gear (its wheels sit at ±this on local X).
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 1000.0f)
        f32 m_MainGearHalfTrack = 2.0f;
        // Nose gear, forward on the centreline.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        f32 m_NoseGearOffsetZ = 2.5f;
        // How far below the body origin the wheels reach when fully extended.
        // Must clear the fuselage collider's half-height or the belly grounds out
        // and the gear can never take the load.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 100.0f)
        f32 m_GearLength = 1.2f;
        // Suspension spring, as a fraction of the aircraft's own weight per metre
        // of compression: 1 = the leg supports exactly the whole aircraft when
        // fully compressed. Mass-scaled inside the system, so it is airframe-
        // independent. Damping is the usual 0 = bouncy, 1 = critical ratio.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_GearStiffness = 12.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_GearDamping = 0.5f;
        // Tyre friction COEFFICIENTS (dimensionless, applied against each leg's
        // own normal force — Coulomb, not a velocity decay). Rolling resistance is
        // what a free-rolling wheel costs you: ~0.02 on tarmac, and it must stay
        // small or it eats the takeoff roll. Raise it hard to model brakes.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_GearRollingResistance = 0.03f;
        // Sideways grip — what stops the aircraft sliding off the side of the
        // runway. A real tyre is around 1; higher just means it never slides.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_GearLateralGrip = 1.5f;

        // --- Live pilot input (sanitized + read each physics step) ---
        // Throttle in [0, 1]; pitch/roll/yaw in [-1, 1] with positive meaning
        // nose-up, roll-starboard (the -X wing drops) and yaw-starboard (the
        // nose swings toward -X) respectively.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_ThrottleInput = 0.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1.0f, Max = 1.0f)
        f32 m_PitchInput = 0.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1.0f, Max = 1.0f)
        f32 m_RollInput = 0.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -1.0f, Max = 1.0f)
        f32 m_YawInput = 0.0f;

        AircraftComponent() = default;
        AircraftComponent(const AircraftComponent&) = default;

        // Field-by-field for the same reason as BoatComponent/VehicleComponent: a
        // whole-struct Math::BitwiseEqual reads the padding the bool members leave
        // behind, and padding contents are indeterminate — so two logically equal
        // components can compare unequal and SceneHierarchyPanel's equality tier
        // records phantom undo steps.
        auto operator==(const AircraftComponent& other) const -> bool
        {
            return m_Enabled == other.m_Enabled &&
                   Math::BitwiseEqual(m_MaxThrust, other.m_MaxThrust) &&
                   Math::BitwiseEqual(m_WingArea, other.m_WingArea) &&
                   Math::BitwiseEqual(m_AirDensity, other.m_AirDensity) &&
                   Math::BitwiseEqual(m_LiftSlope, other.m_LiftSlope) &&
                   Math::BitwiseEqual(m_ZeroLiftCoefficient, other.m_ZeroLiftCoefficient) &&
                   Math::BitwiseEqual(m_StallAngleDeg, other.m_StallAngleDeg) &&
                   Math::BitwiseEqual(m_DragCoefficient, other.m_DragCoefficient) &&
                   Math::BitwiseEqual(m_InducedDragFactor, other.m_InducedDragFactor) &&
                   Math::BitwiseEqual(m_PitchTorque, other.m_PitchTorque) &&
                   Math::BitwiseEqual(m_RollTorque, other.m_RollTorque) &&
                   Math::BitwiseEqual(m_YawTorque, other.m_YawTorque) &&
                   Math::BitwiseEqual(m_ControlAuthoritySpeed, other.m_ControlAuthoritySpeed) &&
                   Math::BitwiseEqual(m_PitchDamping, other.m_PitchDamping) &&
                   Math::BitwiseEqual(m_RollDamping, other.m_RollDamping) &&
                   Math::BitwiseEqual(m_YawDamping, other.m_YawDamping) &&
                   Math::BitwiseEqual(m_WeathervaneStrength, other.m_WeathervaneStrength) &&
                   m_HasLandingGear == other.m_HasLandingGear &&
                   Math::BitwiseEqual(m_MainGearOffsetZ, other.m_MainGearOffsetZ) &&
                   Math::BitwiseEqual(m_MainGearHalfTrack, other.m_MainGearHalfTrack) &&
                   Math::BitwiseEqual(m_NoseGearOffsetZ, other.m_NoseGearOffsetZ) &&
                   Math::BitwiseEqual(m_GearLength, other.m_GearLength) &&
                   Math::BitwiseEqual(m_GearStiffness, other.m_GearStiffness) &&
                   Math::BitwiseEqual(m_GearDamping, other.m_GearDamping) &&
                   Math::BitwiseEqual(m_GearRollingResistance, other.m_GearRollingResistance) &&
                   Math::BitwiseEqual(m_GearLateralGrip, other.m_GearLateralGrip) &&
                   Math::BitwiseEqual(m_ThrottleInput, other.m_ThrottleInput) &&
                   Math::BitwiseEqual(m_PitchInput, other.m_PitchInput) &&
                   Math::BitwiseEqual(m_RollInput, other.m_RollInput) &&
                   Math::BitwiseEqual(m_YawInput, other.m_YawInput);
        }
    };

    // A physics ragdoll (issue #308) built from an animation skeleton's
    // bone hierarchy. FOUNDATION slice: at physics start, JoltScene expands this
    // component into a chain of per-bone rigidbodies linked by SwingTwist joints
    // (the ragdoll-friendly cone + twist constraint), reusing the existing
    // Rigidbody3D / collider / PhysicsJoint3D infrastructure rather than Jolt's
    // dedicated JPH::Ragdoll class. The generated bodies/joints are removed again
    // at physics stop, restoring the authored scene.
    //
    // Skeleton resolution: m_Skeleton (a runtime Ref, NOT serialized) takes
    // precedence; otherwise the skeleton is taken from the SkeletonComponent on
    // m_SkeletonEntity (0 = the entity that owns this component). The bone
    // entities (scene entities tagged with the skeleton's bone names) are found
    // under that same entity's hierarchy via BoneEntityUtils::FindBoneEntityIds.
    //
    // Per parent->child bone link a SwingTwist PhysicsJoint3DComponent is created
    // on the CHILD bone, connected to the parent, pivoting about the parent
    // bone's origin (so the child hangs from its parent like a pendulum link),
    // with m_CollideConnected = false so the ragdoll can fold. A bone that already
    // carries a Rigidbody3DComponent is kept as-is — so authoring the root bone as
    // Static/Kinematic anchors the ragdoll to the world; bones without one get a
    // generated Dynamic body + sphere collider.
    //
    // Foundation limitations (explicit follow-ups, NOT in this slice): no
    // physics->animation pose write-back, no blend modes, no mid-game
    // enable/disable, simple uniform sphere colliders (no per-bone capsule
    // fitting), the joint pivots at the parent bone origin (no anatomically-fitted
    // head/tail placement), and bone transforms are read as world-space (a flat
    // bone layout, matching how JoltBody/JoltScene already interpret transforms).
    struct RagdollComponent
    {
        // Runtime skeleton link. NOT serialized and excluded from operator==;
        // when null the skeleton is resolved from m_SkeletonEntity's
        // SkeletonComponent at physics start.
        OLO_SERIALIZE(Skip)
        Ref<Skeleton> m_Skeleton;

        // Entity whose SkeletonComponent provides the skeleton and under whose
        // hierarchy the bone entities are found. 0 = the entity that owns this
        // RagdollComponent.
        UUID m_SkeletonEntity = 0;

        // Build the ragdoll at physics start when true.
        OLO_PROPERTY()
        bool m_Enabled = true;

        // Per-bone generated body: mass (kg) and the sphere-collider radius (m).
        // Only bones missing a Rigidbody3DComponent get a generated body.
        OLO_PROPERTY()
        f32 m_BoneMass = 1.0f;
        OLO_PROPERTY()
        f32 m_BoneRadius = 0.05f;

        // SwingTwist limits applied to every generated parent->child bone joint:
        // the swing cone half-angle (degrees, used for both cone axes) and the
        // symmetric twist half-range (degrees, applied as [-twist, +twist] about
        // the bone). Both clamp to Jolt-valid ranges in JoltScene::CreateRagdoll.
        OLO_PROPERTY()
        f32 m_SwingLimitDeg = 45.0f;
        OLO_PROPERTY()
        f32 m_TwistLimitDeg = 45.0f;

        // Storage for runtime — non-zero once the ragdoll has been built (mirrors
        // PhysicsJoint3DComponent::m_RuntimeConstraintToken). Excluded from
        // authored-state equality so play-mode enter/exit isn't seen as a change.
        OLO_SERIALIZE(Skip)
        u64 m_RuntimeRagdollToken = 0;

        RagdollComponent() = default;
        RagdollComponent(const RagdollComponent&) = default;

        // m_Skeleton (runtime link) and m_RuntimeRagdollToken (runtime handle) are
        // excluded — compare only the authored fields.
        auto operator==(const RagdollComponent& other) const -> bool
        {
            return m_SkeletonEntity == other.m_SkeletonEntity && m_Enabled == other.m_Enabled && Math::BitwiseEqual(m_BoneMass, other.m_BoneMass) && Math::BitwiseEqual(m_BoneRadius, other.m_BoneRadius) && Math::BitwiseEqual(m_SwingLimitDeg, other.m_SwingLimitDeg) && Math::BitwiseEqual(m_TwistLimitDeg, other.m_TwistLimitDeg);
        }
    };

    // Cloth / soft-body simulation (issue #460). A procedural grid of
    // particles is created as a Jolt soft body at runtime start; it simulates under
    // gravity and collides with the static/rigid world, and the deformed vertices are
    // read back each frame to drive a live render mesh. Every field is authored data —
    // no runtime handles live here (the Jolt soft body lives in JoltScene::m_Cloths and
    // the deforming render mesh in Scene's cloth-runtime map, both keyed by entity UUID,
    // mirroring how the terrain height-field body is kept out of TerrainComponent). That
    // keeps the runtime state out of the component so scene-copy / prefab / serialization
    // all round-trip it automatically (OloHeaderTool generates the tuple + scene YAML +
    // save capture; only the SaveGame Serialize() overload and Lua binding are hand-written).
    //
    // WindSystem coupling (m_WindInfluence) and skeleton attachment (m_AttachmentEntity /
    // m_AttachmentBone — skinned capes / cloaks) are the follow-up slices, both now landed.
    struct ClothComponent
    {
        // Grid resolution: particle counts along the local X (columns) and Z (rows)
        // axes. Clamped to [2, 128] in JoltShapes::CreateClothSharedSettings, so a
        // corrupt value can never blow up the vertex count.
        OLO_PROPERTY()
        u32 m_Columns = 16;
        OLO_PROPERTY()
        u32 m_Rows = 16;

        // Cloth extent in local space (metres), spanning [-Width/2, Width/2] × [-Height/2,
        // Height/2] in the local X–Z plane before the entity transform is applied.
        OLO_PROPERTY()
        f32 m_Width = 2.0f;
        OLO_PROPERTY()
        f32 m_Height = 2.0f;

        // Total cloth mass (kg), spread evenly across the free (unpinned) particles.
        OLO_PROPERTY()
        f32 m_Mass = 1.0f;

        // Edge (stretch/shear) compliance — inverse stiffness in m/N. 0 = inextensible;
        // larger values let the cloth stretch. Bend compliance controls how easily the
        // sheet folds (FLT_MAX in Jolt means "no bend constraint"; a small finite value
        // gives a soft, cloth-like fold).
        OLO_PROPERTY()
        f32 m_Compliance = 0.0f;
        OLO_PROPERTY()
        f32 m_BendCompliance = 0.001f;

        // Linear damping applied to particle velocities each step (Jolt default 0.1).
        OLO_PROPERTY()
        f32 m_LinearDamping = 0.1f;

        // Internal pressure: 0 = a flat sheet of cloth; > 0 inflates the closed surface
        // like a balloon (n·R·T, see JPH::SoftBodyCreationSettings::mPressure).
        OLO_PROPERTY()
        f32 m_Pressure = 0.0f;

        // Constraint solver iterations per physics step (Jolt default 5). More = stiffer
        // and more stable, at higher cost. Clamped to [1, 32] at build.
        OLO_PROPERTY()
        u32 m_Iterations = 5;

        // Which particles are pinned to the world (zero inverse mass) so the cloth hangs.
        OLO_PROPERTY()
        ClothAttachment m_Attachment = ClothAttachment::TopEdge;

        // How strongly the scene's WindSystem pushes this cloth (0 = ignores wind entirely,
        // 1 = full strength). Applied as a uniform per-body force by ClothWindSystem, scaled
        // by m_Mass (issue #460, wind-coupling slice).
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_WindInfluence = 1.0f;

        // Build the soft body at runtime start when true (mirrors RagdollComponent::m_Enabled).
        OLO_PROPERTY()
        bool m_Enabled = true;

        // ── Skeleton attachment (skinned capes / cloaks — issue #460, cape slice) ──
        // Weld this cloth's pinned vertices (the set chosen by m_Attachment — typically
        // the top edge) to a bone of an animated character, so the cloth follows the
        // animation while the free vertices keep simulating under gravity + wind.
        //
        // m_AttachmentEntity is the entity carrying the SkeletonComponent to follow
        // (0 = no skeleton attachment: the pinned vertices stay fixed to the world, the
        // pre-cape behaviour). m_AttachmentBone is the bone name to weld to; an empty
        // (or unresolved) name falls back to the attachment entity's own world transform,
        // so a plain socket entity works too. Each pinned vertex keeps its rest position
        // relative to the resolved bone — captured once at physics start — so author the
        // cloth roughly where it should hang off the character. Nothing runtime is stored
        // here (the weld offsets live in Scene::m_ClothRuntime, keyed by UUID), so the
        // component still round-trips through scene YAML / save-games automatically.
        UUID m_AttachmentEntity = 0;
        std::string m_AttachmentBone;

        ClothComponent() = default;
        ClothComponent(const ClothComponent&) = default;

        // m_AttachmentBone (std::string) makes the component non-trivially-copyable, so the
        // editor undo path and equality-based round-trip checks use this value comparison
        // instead of the byte-level memcmp tier. Floats via Math::BitwiseEqual (rule 2);
        // UUID via static_cast<u64> to dodge the implicit-operator-u64 C2666 ambiguity a
        // defaulted operator== would hit (see docs/agent-rules/cpp-coding-quality.md §7).
        auto operator==(const ClothComponent& other) const -> bool
        {
            return m_Columns == other.m_Columns && m_Rows == other.m_Rows &&
                   Math::BitwiseEqual(m_Width, other.m_Width) && Math::BitwiseEqual(m_Height, other.m_Height) &&
                   Math::BitwiseEqual(m_Mass, other.m_Mass) && Math::BitwiseEqual(m_Compliance, other.m_Compliance) &&
                   Math::BitwiseEqual(m_BendCompliance, other.m_BendCompliance) &&
                   Math::BitwiseEqual(m_LinearDamping, other.m_LinearDamping) &&
                   Math::BitwiseEqual(m_Pressure, other.m_Pressure) && m_Iterations == other.m_Iterations &&
                   m_Attachment == other.m_Attachment && Math::BitwiseEqual(m_WindInfluence, other.m_WindInfluence) &&
                   m_Enabled == other.m_Enabled &&
                   static_cast<u64>(m_AttachmentEntity) == static_cast<u64>(other.m_AttachmentEntity) &&
                   m_AttachmentBone == other.m_AttachmentBone;
        }
    };

    struct TextComponent
    {
        OLO_PROPERTY(Name = "Text", Type = "string")
        std::string TextString;
        Ref<Font> FontAsset = Font::GetDefault();
        OLO_PROPERTY()
        glm::vec4 Color{ 1.0f };
        OLO_PROPERTY()
        f32 Kerning = 0.0f;
        OLO_PROPERTY()
        f32 LineSpacing = 0.0f;
        OLO_SERIALIZE(Clamp, Min = 0.0f)
        f32 MaxWidth = 0.0f; // 0 = no wrapping
        bool DropShadow = false;
        f32 ShadowDistance = 0.02f;
        glm::vec4 ShadowColor{ 0.0f, 0.0f, 0.0f, 1.0f };

        auto operator==(const TextComponent&) const -> bool = default;
    };

    struct ScriptComponent
    {
        std::string ClassName;

        ScriptComponent() = default;
        ScriptComponent(const ScriptComponent&) = default;

        auto operator==(const ScriptComponent&) const -> bool = default;
    };

    struct LuaScriptComponent
    {
        std::string ScriptFile; // Relative path from project assets directory

        LuaScriptComponent() = default;
        LuaScriptComponent(const LuaScriptComponent&) = default;

        auto operator==(const LuaScriptComponent&) const -> bool = default;
    };

    // Cold, editor/scripting-authoring data for AudioSourceComponent (issue #444
    // hot/cold split): playback config, event wiring, and the SoundConfig asset
    // handle. Scene::UpdateAudio's per-frame position-sync loop only reads
    // AudioSourceComponent::Source (see below) — never any of this — so it is
    // heap-owned instead of inline to keep that hot per-entity iteration small.
    // Always allocated (a config semantically always exists for an audio
    // source), unlike PrefabOverrideSets' lazy allocation above.
    struct AudioSourceColdData
    {
        AudioSourceConfig Config;

        // Optional SoundConfig (.olosoundc) preset. When non-zero, Scene::InitAudioRuntime
        // loads the referenced SoundConfigAsset and overwrites Config with its values at
        // playback — a reusable preset shared across entities. Zero means "use the inline
        // Config above".
        AssetHandle SoundConfigHandle = 0;

        // Event-driven audio
        std::string StartEvent; // Event name, e.g. "PlayFootsteps"
        OLO_SERIALIZE(Skip)
        Audio::CommandID StartCommandID; // CRC32 of StartEvent (cached) — runtime, recomputed from StartEvent
        bool UseEventSystem = false;     // If true, uses events instead of direct play

        auto operator==(const AudioSourceColdData& other) const -> bool
        {
            return Math::BitwiseEqual(Config, other.Config) && SoundConfigHandle == other.SoundConfigHandle && StartEvent == other.StartEvent && StartCommandID == other.StartCommandID && UseEventSystem == other.UseEventSystem;
        }
    };

    struct AudioSourceComponent
    {
        // Every property below is a window into the cold m_Cold blob, not the
        // Source field it happens to be anchored to syntactically (OLO_PROPERTY
        // just needs a real field declaration to follow the stack — same
        // precedent as TransformComponent's Rotation/RotationEuler pair above).
        OLO_PROPERTY(Name = "Volume", Type = "float", Get = "comp.GetConfig().VolumeMultiplier", Set = "comp.GetConfig().VolumeMultiplier = {v}; if (comp.Source) comp.Source->SetVolume({v})")
        OLO_PROPERTY(Name = "Pitch", Type = "float", Get = "comp.GetConfig().PitchMultiplier", Set = "comp.GetConfig().PitchMultiplier = {v}; if (comp.Source) comp.Source->SetPitch({v})")
        OLO_PROPERTY(Name = "Priority", Type = "float", Get = "comp.GetConfig().Priority", Set = "comp.GetConfig().Priority = {v}; if (comp.Source) comp.Source->SetPriority({v})")
        OLO_PROPERTY(Name = "PlayOnAwake", Type = "bool", Get = "comp.GetConfig().PlayOnAwake", Set = "comp.GetConfig().PlayOnAwake = {v}")
        OLO_PROPERTY(Name = "Looping", Type = "bool", Get = "comp.GetConfig().Looping", Set = "comp.GetConfig().Looping = {v}; if (comp.Source) comp.Source->SetLooping({v})")
        OLO_PROPERTY(Name = "Spatialization", Type = "bool", Get = "comp.GetConfig().Spatialization", Set = "comp.GetConfig().Spatialization = {v}; if (comp.Source) comp.Source->SetSpatialization({v})")
        OLO_PROPERTY(Name = "AttenuationModel", Type = "int", Get = "static_cast<int>(comp.GetConfig().AttenuationModel)", Set = "comp.GetConfig().AttenuationModel = static_cast<AttenuationModelType>({v}); if (comp.Source) comp.Source->SetAttenuationModel(comp.GetConfig().AttenuationModel)")
        OLO_PROPERTY(Name = "RollOff", Type = "float", Get = "comp.GetConfig().RollOff", Set = "comp.GetConfig().RollOff = {v}; if (comp.Source) comp.Source->SetRollOff({v})")
        OLO_PROPERTY(Name = "MinGain", Type = "float", Get = "comp.GetConfig().MinGain", Set = "comp.GetConfig().MinGain = {v}; if (comp.Source) comp.Source->SetMinGain({v})")
        OLO_PROPERTY(Name = "MaxGain", Type = "float", Get = "comp.GetConfig().MaxGain", Set = "comp.GetConfig().MaxGain = {v}; if (comp.Source) comp.Source->SetMaxGain({v})")
        OLO_PROPERTY(Name = "MinDistance", Type = "float", Get = "comp.GetConfig().MinDistance", Set = "comp.GetConfig().MinDistance = {v}; if (comp.Source) comp.Source->SetMinDistance({v})")
        OLO_PROPERTY(Name = "MaxDistance", Type = "float", Get = "comp.GetConfig().MaxDistance", Set = "comp.GetConfig().MaxDistance = {v}; if (comp.Source) comp.Source->SetMaxDistance({v})")
        OLO_PROPERTY(Name = "ConeInnerAngle", Type = "float", Get = "comp.GetConfig().ConeInnerAngle", Set = "comp.GetConfig().ConeInnerAngle = {v}; if (comp.Source) comp.Source->SetCone(comp.GetConfig().ConeInnerAngle, comp.GetConfig().ConeOuterAngle, comp.GetConfig().ConeOuterGain)")
        OLO_PROPERTY(Name = "ConeOuterAngle", Type = "float", Get = "comp.GetConfig().ConeOuterAngle", Set = "comp.GetConfig().ConeOuterAngle = {v}; if (comp.Source) comp.Source->SetCone(comp.GetConfig().ConeInnerAngle, comp.GetConfig().ConeOuterAngle, comp.GetConfig().ConeOuterGain)")
        OLO_PROPERTY(Name = "ConeOuterGain", Type = "float", Get = "comp.GetConfig().ConeOuterGain", Set = "comp.GetConfig().ConeOuterGain = {v}; if (comp.Source) comp.Source->SetCone(comp.GetConfig().ConeInnerAngle, comp.GetConfig().ConeOuterAngle, comp.GetConfig().ConeOuterGain)")
        OLO_PROPERTY(Name = "DopplerFactor", Type = "float", Get = "comp.GetConfig().DopplerFactor", Set = "comp.GetConfig().DopplerFactor = {v}; if (comp.Source) comp.Source->SetDopplerFactor({v})")
        OLO_PROPERTY(Name = "SoundConfigHandle", Type = "ulong", Get = "static_cast<u64>(comp.GetSoundConfigHandle())", Set = "comp.SetSoundConfigHandle(AssetHandle({v}))")
        OLO_SERIALIZE(Skip)
        Ref<AudioSource> Source = nullptr;

        u64 ActiveEventID = 0; // Runtime handle from AudioPlayback::PostTrigger

        AudioSourceComponent() = default;

        AudioSourceComponent(const AudioSourceComponent& other)
            : Source(other.Source), m_Cold(std::make_unique<AudioSourceColdData>(*other.m_Cold))
        {
        }

        auto operator=(const AudioSourceComponent& other) -> AudioSourceComponent&
        {
            if (this != &other)
            {
                Source = other.Source;
                ActiveEventID = 0;
                *m_Cold = *other.m_Cold;
            }
            return *this;
        }

        AudioSourceComponent(AudioSourceComponent&&) noexcept = default;
        auto operator=(AudioSourceComponent&&) noexcept -> AudioSourceComponent& = default;

        [[nodiscard]] AudioSourceConfig& GetConfig() noexcept
        {
            return m_Cold->Config;
        }
        [[nodiscard]] const AudioSourceConfig& GetConfig() const noexcept
        {
            return m_Cold->Config;
        }
        [[nodiscard]] AssetHandle GetSoundConfigHandle() const noexcept
        {
            return m_Cold->SoundConfigHandle;
        }
        void SetSoundConfigHandle(AssetHandle handle) noexcept
        {
            m_Cold->SoundConfigHandle = handle;
        }
        [[nodiscard]] const std::string& GetStartEvent() const noexcept
        {
            return m_Cold->StartEvent;
        }
        void SetStartEvent(std::string event)
        {
            m_Cold->StartEvent = std::move(event);
        }
        [[nodiscard]] Audio::CommandID GetStartCommandID() const noexcept
        {
            return m_Cold->StartCommandID;
        }
        void SetStartCommandID(Audio::CommandID id) noexcept
        {
            m_Cold->StartCommandID = id;
        }
        [[nodiscard]] bool GetUseEventSystem() const noexcept
        {
            return m_Cold->UseEventSystem;
        }
        void SetUseEventSystem(bool value) noexcept
        {
            m_Cold->UseEventSystem = value;
        }

        // Equality for undo/redo — compares serialized/editor-visible fields only
        auto operator==(const AudioSourceComponent& other) const -> bool
        {
            return *m_Cold == *other.m_Cold;
        }

      private:
        std::unique_ptr<AudioSourceColdData> m_Cold = std::make_unique<AudioSourceColdData>();
    };

    // Regression guard for issue #444: before the hot/cold split
    // AudioSourceComponent carried AudioSourceConfig (~76 bytes) plus a
    // std::string, an AssetHandle, a CommandID and a bool inline; the tight
    // per-frame position-sync loop in Scene::UpdateAudio only ever needs Source.
    static_assert(sizeof(AudioSourceComponent) <= 32, "AudioSourceComponent grew back into hot-array bloat — keep config/strings/handles behind AudioSourceColdData (issue #444)");

    struct AudioListenerComponent
    {
        bool Active = true;
        OLO_SERIALIZE(Flatten)
        AudioListenerConfig Config;

        OLO_SERIALIZE(Skip)
        Ref<AudioListener> Listener;

        AudioListenerComponent() = default;
        AudioListenerComponent(const AudioListenerComponent&) = default;

        // Equality for undo/redo -- compares serialized/editor-visible fields only.
        // This was `= default`, which AudioListenerConfig (three bare floats, no
        // operator==) silently made a DELETED function, dropping the component to
        // SceneHierarchyPanel::DrawComponent's "no undo" tier: edits to a listener were
        // not undoable and nothing said so. Ref<AudioListener> is runtime state
        // (OLO_SERIALIZE(Skip)) and stays out of the comparison, per
        // cpp-coding-quality.md section 7; Config goes through Math::BitwiseEqual because
        // it is float-valued and this is bit-exact change detection, not tolerance.
        auto operator==(const AudioListenerComponent& other) const -> bool
        {
            return Active == other.Active && Math::BitwiseEqual(Config, other.Config);
        }
    };

    // Plays a sound graph (.olosoundgraph) asset on an entity. Mirrors the AudioSourceComponent
    // shape but is driven by SoundGraph's compute-graph audio runtime instead of a raw clip.
    // Per-instance overrides (volume/pitch/loop) live inline on the component; the underlying
    // graph topology comes from the referenced SoundGraphAsset.
    struct AudioSoundGraphComponent
    {
        OLO_PROPERTY(Name = "Volume", Type = "float", Get = "comp.VolumeMultiplier", Set = "comp.VolumeMultiplier = {v}")
        OLO_PROPERTY(Name = "Pitch", Type = "float", Get = "comp.PitchMultiplier", Set = "comp.PitchMultiplier = {v}")
        OLO_PROPERTY(Name = "Looping", Type = "bool", Get = "comp.Looping", Set = "comp.Looping = {v}")
        OLO_PROPERTY(Name = "PlayOnAwake", Type = "bool", Get = "comp.PlayOnAwake", Set = "comp.PlayOnAwake = {v}")
        // Exposed as ulong so scripts can swap the graph at runtime (e.g. pick
        // a stinger per gameplay state). The bound Sound is not torn down here;
        // it rebinds on next Play().
        OLO_PROPERTY()
        AssetHandle SoundGraphHandle = 0;
        f32 VolumeMultiplier = 1.0f;
        f32 PitchMultiplier = 1.0f;
        bool Looping = false;
        bool PlayOnAwake = true;

        // Runtime-only state. Allocated by Scene::InitAudioRuntime; not serialized.
        // No initializer: GCC would destroy the temporary here, where SoundGraphSound is incomplete.
        OLO_SERIALIZE(Skip)
        Ref<Audio::SoundGraph::SoundGraphSound> Sound;

        // Defined in AudioSoundGraphComponent.cpp, where SoundGraphSound is complete.
        AudioSoundGraphComponent();
        ~AudioSoundGraphComponent();
        AudioSoundGraphComponent(const AudioSoundGraphComponent& other);
        auto operator=(const AudioSoundGraphComponent& other) -> AudioSoundGraphComponent&;
        // A move keeps the live Sound. entt moves a pool's last element into the place of a removed
        // one, and through the copy that element would fall silent.
        AudioSoundGraphComponent(AudioSoundGraphComponent&&) noexcept;
        auto operator=(AudioSoundGraphComponent&&) noexcept -> AudioSoundGraphComponent&;

        // Equality for undo/redo — compares serialized/editor-visible fields only.
        // Float fields use Math::BitwiseEqual per cpp-coding-quality §2a.
        auto operator==(const AudioSoundGraphComponent& other) const -> bool
        {
            return static_cast<u64>(SoundGraphHandle) == static_cast<u64>(other.SoundGraphHandle) && Math::BitwiseEqual(VolumeMultiplier, other.VolumeMultiplier) && Math::BitwiseEqual(PitchMultiplier, other.PitchMultiplier) && Looping == other.Looping && PlayOnAwake == other.PlayOnAwake;
        }

        // Gameplay-facing helpers to drive graph input parameters at runtime. Returns
        // false if the component has no live Sound (e.g. graph not instantiated yet
        // because PlayOnAwake was false and Play hasn't been called, or the asset failed
        // to compile). Implementations live in AudioSoundGraphComponent.cpp to avoid
        // pulling SoundGraphSource.h / miniaudio into this header.
        bool SetParameter(const std::string& name, f32 value) const;
        bool SetParameter(const std::string& name, i32 value) const;
        bool SetParameter(const std::string& name, bool value) const;
    };

    // Plays a video file (MPEG-1 .mpg) as a fullscreen overlay — cutscenes, studio logos,
    // splash screens, credits. Decoded frames stream to a GPU texture the renderer
    // composites on top of the scene. The file is referenced by an asset-relative path;
    // the live VideoPlayer is runtime-only (allocated when playback starts, not serialized
    // and not shared across copies).
    struct VideoOverlayComponent
    {
        OLO_PROPERTY(Name = "PlayOnStart", Type = "bool", Get = "comp.PlayOnStart", Set = "comp.PlayOnStart = {v}")
        OLO_PROPERTY(Name = "SkipOnInput", Type = "bool", Get = "comp.SkipOnInput", Set = "comp.SkipOnInput = {v}")
        OLO_PROPERTY(Name = "Looping", Type = "bool", Get = "comp.Looping", Set = "comp.Looping = {v}")
        OLO_PROPERTY(Name = "Volume", Type = "float", Get = "comp.Volume", Set = "comp.Volume = {v}")
        OLO_PROPERTY(Name = "VideoPath", Type = "string", Get = "comp.VideoPath", Set = "comp.VideoPath = {v}")
        std::string VideoPath; // Asset-relative path to the video file.
        bool PlayOnStart = false;
        bool SkipOnInput = true;
        bool Looping = false;
        f32 Volume = 1.0f;

        // Runtime-only state, not serialized and reset to null on copy.
        OLO_SERIALIZE(Skip)
        Ref<VideoPlayer> Player = nullptr;

        VideoOverlayComponent() = default;

        VideoOverlayComponent(const VideoOverlayComponent& other)
            : VideoPath(other.VideoPath),
              PlayOnStart(other.PlayOnStart),
              SkipOnInput(other.SkipOnInput),
              Looping(other.Looping),
              Volume(other.Volume),
              Player(nullptr) // Don't share live playback state across copies.
        {
        }

        auto operator=(const VideoOverlayComponent& other) -> VideoOverlayComponent&
        {
            if (this != &other)
            {
                VideoPath = other.VideoPath;
                PlayOnStart = other.PlayOnStart;
                SkipOnInput = other.SkipOnInput;
                Looping = other.Looping;
                Volume = other.Volume;
                Player = nullptr;
            }
            return *this;
        }

        // A move keeps the live Player: entt moves a pool's last element into the place of a removed one.
        VideoOverlayComponent(VideoOverlayComponent&&) noexcept = default;
        auto operator=(VideoOverlayComponent&&) noexcept -> VideoOverlayComponent& = default;

        // Equality for undo/redo — compares serialized/editor-visible fields only.
        auto operator==(const VideoOverlayComponent& other) const -> bool
        {
            return VideoPath == other.VideoPath && PlayOnStart == other.PlayOnStart && SkipOnInput == other.SkipOnInput && Looping == other.Looping && Math::BitwiseEqual(Volume, other.Volume);
        }
    };

    // Plays a video on a world-space mesh surface — TV screens, monitors, billboards,
    // security-camera feeds. Each frame VideoSystem binds the decoded video texture to the
    // entity material's albedo slot. Same path/runtime split as VideoOverlayComponent.
    struct VideoSurfaceComponent
    {
        OLO_PROPERTY(Name = "AutoPlay", Type = "bool", Get = "comp.AutoPlay", Set = "comp.AutoPlay = {v}")
        OLO_PROPERTY(Name = "Looping", Type = "bool", Get = "comp.Looping", Set = "comp.Looping = {v}")
        OLO_PROPERTY(Name = "Volume", Type = "float", Get = "comp.Volume", Set = "comp.Volume = {v}")
        OLO_PROPERTY(Name = "VideoPath", Type = "string", Get = "comp.VideoPath", Set = "comp.VideoPath = {v}")
        std::string VideoPath; // Asset-relative path to the video file.
        bool AutoPlay = true;
        bool Looping = true;
        f32 Volume = 0.5f;

        // Runtime-only state, not serialized and reset to null on copy.
        OLO_SERIALIZE(Skip)
        Ref<VideoPlayer> Player = nullptr;

        VideoSurfaceComponent() = default;

        VideoSurfaceComponent(const VideoSurfaceComponent& other)
            : VideoPath(other.VideoPath),
              AutoPlay(other.AutoPlay),
              Looping(other.Looping),
              Volume(other.Volume),
              Player(nullptr)
        {
        }

        auto operator=(const VideoSurfaceComponent& other) -> VideoSurfaceComponent&
        {
            if (this != &other)
            {
                VideoPath = other.VideoPath;
                AutoPlay = other.AutoPlay;
                Looping = other.Looping;
                Volume = other.Volume;
                Player = nullptr;
            }
            return *this;
        }

        // A move keeps the live Player: entt moves a pool's last element into the place of a removed one.
        VideoSurfaceComponent(VideoSurfaceComponent&&) noexcept = default;
        auto operator=(VideoSurfaceComponent&&) noexcept -> VideoSurfaceComponent& = default;

        auto operator==(const VideoSurfaceComponent& other) const -> bool
        {
            return VideoPath == other.VideoPath && AutoPlay == other.AutoPlay && Looping == other.Looping && Math::BitwiseEqual(Volume, other.Volume);
        }
    };

    // Note: MeshComponent, AnimationStateComponent,
    // and SkeletonComponent are now defined in OloEngine/Animation/AnimatedMeshComponents.h
    // which is already included above

    // Material component for storing PBR material data
    struct MaterialComponent
    {
        OLO_PROPERTY(Name = "AlbedoColor", Type = "vec4", Get = "comp.m_Material.GetBaseColorFactor()", Set = "comp.m_Material.SetBaseColorFactor({v})")
        OLO_PROPERTY(Name = "Metallic", Type = "float", Min = "0", Max = "1", Get = "comp.m_Material.GetMetallicFactor()", Set = "comp.m_Material.SetMetallicFactor({v})")
        OLO_PROPERTY(Name = "Roughness", Type = "float", Min = "0", Max = "1", Get = "comp.m_Material.GetRoughnessFactor()", Set = "comp.m_Material.SetRoughnessFactor({v})")
        OLO_PROPERTY(Name = "Emissive", Type = "vec4", Get = "comp.m_Material.GetEmissiveFactor()", Set = "comp.m_Material.SetEmissiveFactor({v})")
        // Lua and MCP expose material kind and skin profile. C# exposes the four factors above.
        // MCP diagnostics reuses the setter path without widening the C# API.
        OLO_PROPERTY(Name = "NormalScale", Type = "float", MCPOnly = "true", Get = "comp.m_Material.GetNormalScale()", Set = "comp.m_Material.SetNormalScale({v})", Min = "0")
        OLO_PROPERTY(Name = "MaterialKind", Type = "int", MCPOnly = "true", Get = "static_cast<int>(comp.m_Material.GetMaterialKind())", Set = "comp.m_Material.SetMaterialKind(static_cast<MaterialKind>({v}))", Min = "0", Max = "3")
        OLO_PROPERTY(Name = "SkinProfile", Type = "ulong", MCPOnly = "true", Get = "comp.m_Material.GetSkinProfileHandle()", Set = "comp.m_Material.SetSkinProfileHandle({v})")
        OLO_PROPERTY(Name = "Transmission", Type = "float", MCPOnly = "true", Get = "comp.m_Material.GetTransmissionFactor()", Set = "comp.m_Material.SetTransmissionFactor({v})", Min = "0", Max = "1")
        OLO_PROPERTY(Name = "IOR", Type = "float", MCPOnly = "true", Get = "comp.m_Material.GetIOR()", Set = "comp.m_Material.SetIOR({v})", Min = "1")
        OLO_PROPERTY(Name = "Thickness", Type = "float", MCPOnly = "true", Get = "comp.m_Material.GetThicknessFactor()", Set = "comp.m_Material.SetThicknessFactor({v})", Min = "0")
        OLO_PROPERTY(Name = "AttenuationColor", Type = "vec3", MCPOnly = "true", Get = "comp.m_Material.GetAttenuationColor()", Set = "comp.m_Material.SetAttenuationColor({v})", Min = "0", Max = "1")
        OLO_PROPERTY(Name = "AttenuationDistance", Type = "float", MCPOnly = "true", Get = "comp.m_Material.GetAttenuationDistance()", Set = "comp.m_Material.SetAttenuationDistance({v})", Min = "0")
        Material m_Material;
        AssetHandle m_ShaderGraphHandle = 0;

        MaterialComponent() = default;
        MaterialComponent(const Material& material) : m_Material(material) {}
        MaterialComponent(const MaterialComponent&) = default;

        // Manual operator== — Material lacks defaulted ==, AssetHandle/UUID
        // triggers C2666. Compare the PBR factors bit-exactly via Math::BitwiseEqual
        // and the asset handle via u64. This is a hand-maintained PER-FIELD
        // list: a serialized Material field missing here makes its inspector
        // edits invisible to undo.
        // Maps compare by PATH IDENTITY — the serialized property an edit
        // would change — not by texel content.
        auto operator==(const MaterialComponent& other) const -> bool
        {
            if (!Math::BitwiseEqual(m_Material.GetBaseColorFactor(), other.m_Material.GetBaseColorFactor()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetMetallicFactor(), other.m_Material.GetMetallicFactor()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetRoughnessFactor(), other.m_Material.GetRoughnessFactor()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetEmissiveFactor(), other.m_Material.GetEmissiveFactor()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetNormalScale(), other.m_Material.GetNormalScale()))
                return false;
            if (m_Material.GetMaterialKind() != other.m_Material.GetMaterialKind())
                return false;
            if (static_cast<u64>(m_Material.GetSkinProfileHandle()) != static_cast<u64>(other.m_Material.GetSkinProfileHandle()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetTransmissionFactor(), other.m_Material.GetTransmissionFactor()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetIOR(), other.m_Material.GetIOR()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetThicknessFactor(), other.m_Material.GetThicknessFactor()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetAttenuationColor(), other.m_Material.GetAttenuationColor()))
                return false;
            if (!Math::BitwiseEqual(m_Material.GetAttenuationDistance(), other.m_Material.GetAttenuationDistance()))
                return false;
            const auto samePath = [](const Ref<Texture2D>& a, const Ref<Texture2D>& b)
            {
                const bool aSet = a && !a->GetPath().empty();
                const bool bSet = b && !b->GetPath().empty();
                if (aSet != bSet)
                    return false;
                return !aSet || a->GetPath() == b->GetPath();
            };
            if (!samePath(m_Material.GetAlbedoMap(), other.m_Material.GetAlbedoMap()) ||
                !samePath(m_Material.GetNormalMap(), other.m_Material.GetNormalMap()) ||
                !samePath(m_Material.GetMetallicRoughnessMap(), other.m_Material.GetMetallicRoughnessMap()) ||
                !samePath(m_Material.GetAOMap(), other.m_Material.GetAOMap()) ||
                !samePath(m_Material.GetEmissiveMap(), other.m_Material.GetEmissiveMap()))
                return false;
            return static_cast<u64>(m_ShaderGraphHandle) == static_cast<u64>(other.m_ShaderGraphHandle);
        }
    };

    // Per-imported-material patches (issue #1533). Where a MaterialComponent
    // replaces the material of EVERY submesh, each MaterialOverride names one
    // IMPORTED material (Material::GetName(), what the glTF importer called it)
    // and patches a COPY of it: kind, skin profile, thickness, and optionally the
    // base colour / roughness / metallic factors. The shared imported material is
    // never touched. Built for a skinned body whose nose, tongue, gums and lips
    // are submeshes of one mesh and each need their own skin profile.
    //
    // Precedence on every path that shades or records the entity's submeshes
    // (see Renderer/SubmeshMaterialResolve.h): MaterialComponent -> a matching
    // patch -> the imported material -> engine default. Every such path asks
    // Scene::PrepareMaterialOverrides for the patches, so the draw, the GPU Scene
    // record, the lightmap bake and olo_material_get agree.
    //
    // All-trivial apart from the runtime cache, so scene YAML and the binary
    // sidecar are generated. Deliberately not C#-annotated (a container has no
    // OLO_PROPERTY shape) and not Lua-exposed: MaterialComponent's Lua surface is
    // per-factor on one material, and a list of named patches is authoring data
    // edited in the inspector, not a runtime-tuning lever.
    struct MaterialOverridesComponent
    {
        TArray<MaterialOverride> m_Overrides;

        // Runtime only: the patched copies this entity shades with, rebuilt by
        // Scene::PrepareMaterialOverrides whenever the list, the mesh or an
        // imported material changes. Never serialized, never compared, and a copy
        // of the component starts with an empty cache (MaterialOverrideCache's
        // copy constructor), so Play, duplication and undo snapshots never share
        // Material objects between entities.
        OLO_SERIALIZE(Skip)
        MaterialOverrideCache m_Cache;

        MaterialOverridesComponent() = default;

        // The cache is derived state: two components with the same authored list
        // are equal whatever either has built.
        auto operator==(const MaterialOverridesComponent& other) const -> bool
        {
            return m_Overrides == other.m_Overrides;
        }
    };

    // 3D Light Components

    struct DirectionalLightComponent
    {
        glm::vec3 m_Direction = { 0.0f, -1.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec3 m_Color = { 1.0f, 1.0f, 1.0f };
        OLO_PROPERTY()
        f32 m_Intensity = 1.0f;
        OLO_PROPERTY()
        bool m_CastShadows = true;
        bool m_CascadeDebugVisualization = false;
        OLO_PROPERTY()
        // Per-light opt-in for hybrid ray-traced shadows (issue #1056). Only
        // meaningful when ShadowSettings::Technique is RayTraced; on a device
        // without hardware ray tracing, on the forward paths, or once the
        // four-channel mask budget is spent, this light falls back to its shadow
        // map with a counted reason (Renderer/Shadow/ShadowTechnique.h). It is
        // per-light rather than global because #979 keeps raster shadow maps as
        // a permanent tier: a scene mixes the two deliberately.
        //
        // Takes over one of the explicit padding bytes below rather than growing
        // the component, so the BitwiseEqualLayoutTest size assertion is unchanged.
        bool m_RayTracedShadows = false;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;

        // Shadow settings.
        //
        // Constant depth bias in SHADOW-MAP TEXELS of the cascade doing the
        // lookup (issue #1119). Renamed from m_ShadowBias, which held a raw
        // normalized-cascade-depth number: the cascade's orthographic range is
        // 400 m of z-padding plus its own extent, so 0.005 there meant 2-13 m
        // of world depth and every sample scene rendered its ground shadows
        // clear of their casters. The rename is deliberate - a scene file that
        // still carries the old `ShadowBias` key gets the (correct) default
        // rather than having its number silently reinterpreted in a new unit.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 16.0f)
        f32 m_ShadowDepthBiasTexels = 2.0f;
        // Receiver offset along the shading normal, in WORLD METRES, applied
        // before the light-space projection. It does NOT scale with the
        // cascade, and it is not what detaches a shadow from its caster: at a
        // 52-degree sun, 0.1 m moves the shadow 0.13 m.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_ShadowNormalBias = 0.01f;
        f32 m_MaxShadowDistance = 200.0f;
        f32 m_CascadeSplitLambda = 0.5f;
        // The normal offset that DOES scale with the cascade: in texels of the
        // cascade sampled, times the sine of the angle to the light (#2215).
        // About 2 clears the self-shadowing of flat ground under any sun, so
        // the depth bias above can stay near 1 and small things close to a wall
        // keep their shadow. 0 leaves the pair above alone.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 8.0f)
        f32 m_ShadowNormalBiasTexels = 0.0f;
        // How far the first and finest cascade reaches for a viewer on the
        // ground, in metres; it grows with the viewer's height above the
        // terrain (Renderer/Shadow/CascadeLayout.h). 0: the splits follow
        // m_CascadeSplitLambda from the near plane instead.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_FirstCascadeDistance = 0.0f;

        DirectionalLightComponent() = default;
        DirectionalLightComponent(const DirectionalLightComponent&) = default;

        auto operator==(const DirectionalLightComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(DirectionalLightComponent) == 56, "DirectionalLightComponent must have no padding: see BitwiseEqualLayoutTest");

    struct PointLightComponent
    {
        OLO_PROPERTY()
        glm::vec3 m_Color = { 1.0f, 1.0f, 1.0f };
        OLO_PROPERTY()
        f32 m_Intensity = 1.0f;
        OLO_PROPERTY()
        f32 m_Range = 10.0f;      // Falloff range
        f32 m_Attenuation = 2.0f; // Attenuation power
        OLO_PROPERTY()
        bool m_CastShadows = false;
        OLO_PROPERTY()
        // Per-light opt-in for hybrid ray-traced shadows (issue #1056). Only
        // meaningful when ShadowSettings::Technique is RayTraced; on a device
        // without hardware ray tracing, on the forward paths, or once the
        // four-channel mask budget is spent, this light falls back to its shadow
        // map with a counted reason (Renderer/Shadow/ShadowTechnique.h). It is
        // per-light rather than global because #979 keeps raster shadow maps as
        // a permanent tier: a scene mixes the two deliberately.
        //
        // Takes over one of the explicit padding bytes below rather than growing
        // the component, so the BitwiseEqualLayoutTest size assertion is unchanged.
        bool m_RayTracedShadows = false;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;

        // Shadow settings
        f32 m_ShadowBias = 0.005f;
        f32 m_ShadowNormalBias = 0.01f;

        PointLightComponent() = default;
        PointLightComponent(const PointLightComponent&) = default;

        auto operator==(const PointLightComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(PointLightComponent) == 36, "PointLightComponent must have no padding: see BitwiseEqualLayoutTest");

    struct SpotLightComponent
    {
        glm::vec3 m_Direction = { 0.0f, -1.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec3 m_Color = { 1.0f, 1.0f, 1.0f };
        OLO_PROPERTY()
        f32 m_Intensity = 1.0f;
        OLO_PROPERTY()
        f32 m_Range = 10.0f;
        OLO_PROPERTY()
        f32 m_InnerCutoff = 12.5f; // Inner cone angle in degrees
        OLO_PROPERTY()
        f32 m_OuterCutoff = 17.5f; // Outer cone angle in degrees
        f32 m_Attenuation = 2.0f;
        OLO_PROPERTY()
        bool m_CastShadows = false;
        OLO_PROPERTY()
        // Per-light opt-in for hybrid ray-traced shadows (issue #1056). Only
        // meaningful when ShadowSettings::Technique is RayTraced; on a device
        // without hardware ray tracing, on the forward paths, or once the
        // four-channel mask budget is spent, this light falls back to its shadow
        // map with a counted reason (Renderer/Shadow/ShadowTechnique.h). It is
        // per-light rather than global because #979 keeps raster shadow maps as
        // a permanent tier: a scene mixes the two deliberately.
        //
        // Takes over one of the explicit padding bytes below rather than growing
        // the component, so the BitwiseEqualLayoutTest size assertion is unchanged.
        bool m_RayTracedShadows = false;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;

        // Shadow settings
        f32 m_ShadowBias = 0.005f;
        f32 m_ShadowNormalBias = 0.01f;

        SpotLightComponent() = default;
        SpotLightComponent(const SpotLightComponent&) = default;

        auto operator==(const SpotLightComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(SpotLightComponent) == 56, "SpotLightComponent must have no padding: see BitwiseEqualLayoutTest");

    // Sphere area light: a light with a physical radius producing soft specular
    // highlights via the Karis 2013 representative-point technique. Diffuse uses
    // a solid-angle correction so the BRDF stays energy-conserving as radius -> 0
    // (matches a point light).
    struct SphereAreaLightComponent
    {
        OLO_PROPERTY()
        glm::vec3 m_Color = { 1.0f, 1.0f, 1.0f };
        OLO_PROPERTY()
        f32 m_Intensity = 1.0f;
        OLO_PROPERTY()
        f32 m_Radius = 0.5f; // Physical emitter radius (world units)
        OLO_PROPERTY()
        f32 m_Range = 10.0f; // Falloff range
        OLO_PROPERTY()
        // Opt-in hard shadows: the emitter is treated as a point at its centre
        // (representative point) and borrows a slot from the point-light cubemap
        // shadow pool (max 4, shared with point lights). Soft penumbra sized from
        // m_Radius (PCSS) is a Phase-2 follow-up. Like point/spot shadows, the
        // shadow only applies on the non-Forward+ shading path (<8 active lights).
        bool m_CastShadows = false;
        OLO_PROPERTY()
        // Per-light opt-in for hybrid ray-traced shadows (issue #1056). Only
        // meaningful when ShadowSettings::Technique is RayTraced; on a device
        // without hardware ray tracing, on the forward paths, or once the
        // four-channel mask budget is spent, this light falls back to its shadow
        // map with a counted reason (Renderer/Shadow/ShadowTechnique.h). It is
        // per-light rather than global because #979 keeps raster shadow maps as
        // a permanent tier: a scene mixes the two deliberately.
        //
        // Takes over one of the explicit padding bytes below rather than growing
        // the component, so the BitwiseEqualLayoutTest size assertion is unchanged.
        bool m_RayTracedShadows = false;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;

        SphereAreaLightComponent() = default;
        SphereAreaLightComponent(const SphereAreaLightComponent&) = default;

        auto operator==(const SphereAreaLightComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(SphereAreaLightComponent) == 28, "SphereAreaLightComponent must have no padding: see BitwiseEqualLayoutTest");

    // Environment map component for skybox and IBL
    struct EnvironmentMapComponent
    {
        AssetHandle m_EnvironmentMapAsset = 0;
        std::string m_FilePath;               // Path to HDR/EXR file OR folder containing cubemap faces
        Ref<EnvironmentMap> m_EnvironmentMap; // Cached environment map (loaded from file path)

        // Cubemap mode: if true, m_FilePath is a folder with right.jpg, left.jpg, top.jpg, bottom.jpg, front.jpg, back.jpg
        // If false, m_FilePath is an HDR/EXR equirectangular file
        bool m_IsCubemapFolder = true; // Default to cubemap folder mode

        // Skybox display settings
        bool m_EnableSkybox = true;
        f32 m_Rotation = 0.0f;   // Rotation around Y axis in degrees
        f32 m_Exposure = 1.0f;   // Exposure multiplier
        f32 m_BlurAmount = 0.0f; // Blur for background (0 = sharp, 1 = fully blurred)

        // IBL settings
        bool m_EnableIBL = true;
        f32 m_IBLIntensity = 1.0f;

        // Diffuse-irradiance generator selection. False = Monte-Carlo cubemap
        // convolution (production default — IrradianceConvolutionAdvanced.glsl, ~1024
        // samples per output texel). True = L2 spherical-harmonics projection
        // (IrradianceFromSH.glsl, 9 coefficients, ~100x faster generation).
        // Output texture is the same RGBA32F irradiance cubemap in both cases
        // so no PBR shader cares which path produced it.
        // Editor-toggled at runtime; flipping the value drops the cached
        // EnvironmentMap and forces a regen on the next OnUpdateRuntime tick.
        bool m_UseSphericalHarmonics = false;

        // Tint/color adjustment
        glm::vec3 m_Tint = glm::vec3(1.0f);

        EnvironmentMapComponent() = default;
        EnvironmentMapComponent(const EnvironmentMapComponent&) = default;
        explicit EnvironmentMapComponent(const std::string& filepath) : m_FilePath(filepath) {}

        // Manual operator== — AssetHandle is UUID (implicit u64 → C2666);
        // Ref<EnvironmentMap> compares by pointer which is what we want for
        // undo (a different loaded cache means a real change).
        auto operator==(const EnvironmentMapComponent& other) const -> bool
        {
            if (static_cast<u64>(m_EnvironmentMapAsset) != static_cast<u64>(other.m_EnvironmentMapAsset))
                return false;
            if (m_FilePath != other.m_FilePath)
                return false;
            if (m_EnvironmentMap.Raw() != other.m_EnvironmentMap.Raw())
                return false;
            return m_IsCubemapFolder == other.m_IsCubemapFolder && m_EnableSkybox == other.m_EnableSkybox && m_EnableIBL == other.m_EnableIBL && m_UseSphericalHarmonics == other.m_UseSphericalHarmonics && Math::BitwiseEqual(m_Rotation, other.m_Rotation) && Math::BitwiseEqual(m_Exposure, other.m_Exposure) && Math::BitwiseEqual(m_BlurAmount, other.m_BlurAmount) && Math::BitwiseEqual(m_IBLIntensity, other.m_IBLIntensity) && Math::BitwiseEqual(m_Tint, other.m_Tint);
        }
    };

    // The sky of a day, computed from the air (Atmosphere/ClearAir.h, issue
    // #2190). Bakes into the same kind of cubemap + IBL texture set as
    // EnvironmentMapComponent so PBR shaders consume the result identically.
    //
    // With a TimeOfDayComponent in the scene the clock gives the sun, its strength
    // and the night, and the same air lights the directional light, the fog and the
    // clouds. Without one the sky stands still with the sun given here, and the
    // directional light stays as authored.
    //
    // When both this and EnvironmentMapComponent live on the scene, the
    // procedural sky wins — the file-based component stays available so users
    // can swap back without losing the asset reference.
    struct ProceduralSkyComponent
    {
        OLO_PROPERTY()
        glm::vec3 m_SunDirection = glm::vec3(0.3f, 0.7f, 0.4f); // Toward sun, world space
        // Haze: 1 = none at all, 2.2 = a clear winter day in the Alps, 2.5 = a clear
        // day, 6 = hazy, 10 = thick haze. The weather multiplies what is above 1.
        OLO_PROPERTY()
        f32 m_Turbidity = 2.5f;
        // The sun's light above the air, in the units of a directional light's
        // intensity; the sky's brightness goes with it. Used without a
        // TimeOfDayComponent (which has m_SunIntensityMax). About 1.25 times the
        // intensity of the light that stands for this sun: the air keeps a fifth.
        OLO_PROPERTY()
        f32 m_SunStrength = 3.0f;
        // The share of its light the land around throws back into the sky: 0.2
        // meadow and forest, 0.3 bare ground, 0.6 and more under snow.
        OLO_PROPERTY()
        f32 m_GroundBrightness = 0.3f;
        // The height above the sea of the world's y = 0. The sky is darker and
        // bluer high up. The camera's own height counts when a clock runs the sky.
        OLO_PROPERTY()
        f32 m_AltitudeMetres = 0.0f;
        OLO_PROPERTY()
        f32 m_SunIntensity = 1.0f; // Brightness multiplier of the drawn disc only
        OLO_PROPERTY()
        f32 m_SunDiskSize = 1.0f; // Multiplier on solar angular radius (~0.265 deg nominal)
        OLO_PROPERTY()
        bool m_ShowSunDisk = true;

        // (m_LinkSunToDirectionalLight was retired by issue #633: the
        // TimeOfDayComponent + TimeOfDaySystem drive the directional light AND
        // this sky's sun from one ephemeris, replacing the old per-tick pull.)

        OLO_PROPERTY()
        bool m_EnableSkybox = true;
        OLO_PROPERTY()
        bool m_EnableIBL = true;
        OLO_PROPERTY()
        f32 m_IBLIntensity = 1.0f;

        // Bake resolution. 256 is enough for a smooth sky; bump to 512 if
        // crisper sun edges are required at the cost of bake time.
        // Intentionally NOT an OLO_PROPERTY (so not script-exposed): unlike the
        // visual params, changing it reallocates the cubemap and forces a full
        // re-bake + IBL convolution, so it's an authoring-time setting tuned in
        // the editor inspector, not something to drive per-frame from scripts.
        u32 m_CubemapResolution = 256;

        // Runtime caches (not serialised, left out of operator==): what this frame
        // shows, the authored inputs it was baked for (0 = bake again), and the
        // keyframes and pictures behind it (issues #1993, #2190). A copy of the
        // component starts with no keyframes and bakes its own.
        OLO_SERIALIZE(Skip)
        Ref<EnvironmentMap> m_EnvironmentMap;
        OLO_SERIALIZE(Skip)
        u64 m_LastBakeHash = 0;
        OLO_SERIALIZE(Skip)
        TimeOfDaySkyHolder m_TimeOfDaySky;

        ProceduralSkyComponent() = default;
        ProceduralSkyComponent(const ProceduralSkyComponent&) = default;

        auto operator==(const ProceduralSkyComponent& other) const -> bool
        {
            // Authored fields only: a running clock shows a new environment several
            // times a second, which would read as an edit to undo.
            return m_CubemapResolution == other.m_CubemapResolution &&
                   m_ShowSunDisk == other.m_ShowSunDisk &&
                   m_EnableSkybox == other.m_EnableSkybox &&
                   m_EnableIBL == other.m_EnableIBL &&
                   Math::BitwiseEqual(m_SunDirection, other.m_SunDirection) &&
                   Math::BitwiseEqual(m_Turbidity, other.m_Turbidity) &&
                   Math::BitwiseEqual(m_SunStrength, other.m_SunStrength) &&
                   Math::BitwiseEqual(m_GroundBrightness, other.m_GroundBrightness) &&
                   Math::BitwiseEqual(m_AltitudeMetres, other.m_AltitudeMetres) &&
                   Math::BitwiseEqual(m_SunIntensity, other.m_SunIntensity) &&
                   Math::BitwiseEqual(m_SunDiskSize, other.m_SunDiskSize) &&
                   Math::BitwiseEqual(m_IBLIntensity, other.m_IBLIntensity);
        }
    };

    // Procedural "Star Nest" nebula sky — a raymarched volumetric fractal
    // (Pablo Roman Andrioli's shadertoy, https://www.shadertoy.com/view/XlfGRj).
    // Bakes into the same cubemap + IBL texture set as ProceduralSkyComponent,
    // so PBR shaders, reflection probes and SSR all reflect the nebula
    // identically — this is the "skybox reflectiveness" feature (issue #292).
    //
    // The component holds *parameters* and a *cache*; when parameters drift
    // (detected via a StarNest parameter hash), Scene::LoadAndRenderSkybox
    // regenerates the EnvironmentMap on the next tick.
    //
    // Precedence when several sky components coexist on one scene:
    // StarNestSky > ProceduralSky > EnvironmentMap — the explicit nebula wins.
    struct StarNestSkyComponent
    {
        OLO_PROPERTY()
        glm::vec3 m_Offset = glm::vec3(1.0f, 0.5f, 0.5f); // Camera position in the nebula field
        OLO_PROPERTY()
        f32 m_Rotation1 = 0.5f; // Whole-sky rotation, xz plane (radians)
        OLO_PROPERTY()
        f32 m_Rotation2 = 0.8f; // Whole-sky rotation, xy plane (radians)
        OLO_PROPERTY()
        f32 m_Formuparam = 0.53f; // Fold constant in p = abs(p)/dot(p,p) - formuparam
        OLO_PROPERTY()
        f32 m_StepSize = 0.1f; // March step length
        OLO_PROPERTY()
        f32 m_Tile = 0.85f; // Tiling-fold half period
        OLO_PROPERTY()
        f32 m_Brightness = 0.0015f; // Per-step coloring brightness
        OLO_PROPERTY()
        f32 m_DarkMatter = 0.3f; // Dark-matter occlusion strength
        OLO_PROPERTY()
        f32 m_DistFading = 0.73f; // Per-step distance fade
        OLO_PROPERTY()
        f32 m_Saturation = 0.85f; // 0 = greyscale, 1 = full colour
        OLO_PROPERTY()
        f32 m_Intensity = 1.0f; // Overall output multiplier
        OLO_PROPERTY()
        i32 m_Iterations = 17; // Inner fractal iterations [1, 40]
        OLO_PROPERTY()
        i32 m_VolSteps = 20; // Volumetric march steps [1, 40]

        OLO_PROPERTY()
        bool m_EnableSkybox = true;
        OLO_PROPERTY()
        bool m_EnableIBL = true;
        OLO_PROPERTY()
        f32 m_IBLIntensity = 1.0f;

        // Bake resolution. Intentionally NOT an OLO_PROPERTY (not script-exposed):
        // changing it reallocates the cubemap and forces a full re-bake + IBL
        // convolution, so it's an authoring-time setting, not a per-frame knob.
        u32 m_CubemapResolution = 256;

        // Runtime cache (not serialised). Regenerated by
        // Scene::LoadAndRenderSkybox when m_LastBakeHash != HashParameters(...).
        OLO_SERIALIZE(Skip)
        Ref<EnvironmentMap> m_EnvironmentMap;
        OLO_SERIALIZE(Skip)
        u64 m_LastBakeHash = 0;

        StarNestSkyComponent() = default;
        StarNestSkyComponent(const StarNestSkyComponent&) = default;

        auto operator==(const StarNestSkyComponent& other) const -> bool
        {
            // Compare authored/persistent state only. m_EnvironmentMap and
            // m_LastBakeHash are a runtime bake cache mutated by
            // Scene::LoadAndRenderSkybox; including them would report the
            // component as "changed" purely because a re-bake happened,
            // producing spurious editor undo/redo churn.
            return m_CubemapResolution == other.m_CubemapResolution &&
                   m_Iterations == other.m_Iterations &&
                   m_VolSteps == other.m_VolSteps &&
                   m_EnableSkybox == other.m_EnableSkybox &&
                   m_EnableIBL == other.m_EnableIBL &&
                   Math::BitwiseEqual(m_Offset, other.m_Offset) &&
                   Math::BitwiseEqual(m_Rotation1, other.m_Rotation1) &&
                   Math::BitwiseEqual(m_Rotation2, other.m_Rotation2) &&
                   Math::BitwiseEqual(m_Formuparam, other.m_Formuparam) &&
                   Math::BitwiseEqual(m_StepSize, other.m_StepSize) &&
                   Math::BitwiseEqual(m_Tile, other.m_Tile) &&
                   Math::BitwiseEqual(m_Brightness, other.m_Brightness) &&
                   Math::BitwiseEqual(m_DarkMatter, other.m_DarkMatter) &&
                   Math::BitwiseEqual(m_DistFading, other.m_DistFading) &&
                   Math::BitwiseEqual(m_Saturation, other.m_Saturation) &&
                   Math::BitwiseEqual(m_Intensity, other.m_Intensity) &&
                   Math::BitwiseEqual(m_IBLIntensity, other.m_IBLIntensity);
        }
    };

    // ─────────────────────────────────────────────────────────────────────────
    // Atmosphere & weather (issue #633): weather director, astronomical
    // time-of-day, volumetric cloudscape. Scene-singleton-by-convention like the
    // sky components above — consumers use the first registry entity.
    // ─────────────────────────────────────────────────────────────────────────

    // Named weather states the director can transition between.
    enum class WeatherStateId : i32
    {
        Clear = 0,
        Overcast = 1,
        Rain = 2,
        Storm = 3,
        Snow = 4,
        FogBank = 5
    };

    // Precipitation kind selected by a weather preset. Numeric values are
    // pinned to PrecipitationType in Renderer/PostProcessSettings.h (which
    // Components.h deliberately does not include); WeatherSystem.cpp
    // static_asserts the correspondence.
    enum class WeatherPrecipitationType : i32
    {
        Snow = 0,
        Rain = 1,
        Hail = 2,
        Sleet = 3
    };

    // The curated weather-facing parameter set one weather state authors —
    // spanning all five coupled subsystems (clouds, fog, wind, precipitation,
    // snow accumulation) plus the lighting/surface response. All-trivial and
    // all-public on purpose: OloHeaderTool serializes it as a nested YAML
    // sub-map inside WeatherStateComponent (issue #451 nested-struct slice).
    // NOT an ECS component — do not rename to *Component (the codegen scan
    // sweeps any such name into the generated component lists).
    struct WeatherPreset
    {
        // Clouds (consumed by CloudscapeComponent's renderer when present)
        f32 CloudCoverage = 0.3f;  // [0,1] sky fraction covered
        f32 CloudDensity = 0.5f;   // [0,1] optical density scale
        f32 CloudTypeBlend = 0.5f; // 0 = flat stratus, 1 = towering cumulus
        f32 CloudWetness = 0.0f;   // [0,1] darkens cloud bases (rain-laden look)

        // Fog (drives the weather-facing subset of FogSettings)
        f32 FogDensity = 0.005f;
        glm::vec3 FogColor = glm::vec3(0.55f, 0.6f, 0.7f); // without a computed sky only (FogSettings::Color)
        f32 FogHeightFalloff = 0.08f;
        f32 FogMaxOpacity = 1.0f;

        // Wind (drives the weather-facing subset of WindSettings)
        f32 WindSpeed = 3.0f;        // m/s
        f32 WindGustStrength = 0.2f; // [0,1]
        f32 WindTurbulence = 0.3f;

        // Precipitation (drives the weather-facing subset of PrecipitationSettings)
        WeatherPrecipitationType PrecipitationKind = WeatherPrecipitationType::Rain;
        f32 PrecipitationIntensity = 0.0f; // [0,1]

        // Snow accumulation (drives the weather-facing subset of SnowAccumulationSettings)
        f32 SnowAccumulationRate = 0.02f; // m/s of settled snow while snowing

        // Lighting / surface response
        // [0,1] The share of the sun the clouds keep from the ground, beyond the
        // per-pixel cloud shadow. The same share of the blue sky goes behind them,
        // and the light they let through comes from the whole sky instead. It is no
        // brightness: below about 0.8 a closed cover still shows blue sky and a sun.
        f32 SunDimming = 0.0f;
        f32 Haze = 1.0f;          // how much haze the air holds, over the scene's own (ProceduralSkyComponent::m_Turbidity)
        f32 WetnessTarget = 0.0f; // [0,1] surface wetness this state drives toward

        // Enable flags. Grouped at the tail so the layout has no alignment holes
        // (issue #1019): operator== below is a whole-object memcmp and unnamed
        // padding is unspecified. Serialized by name, so the order is free.
        bool FogEnabled = false;
        bool PrecipitationEnabled = false;
        bool SnowAccumulationEnabled = false;
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;

        auto operator==(const WeatherPreset& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(WeatherPreset) == 80, "WeatherPreset must have no padding: see BitwiseEqualLayoutTest");

    // Authored defaults for each named weather state. A free function (not a
    // member) so the WeatherPreset/WeatherStateComponent struct bodies stay
    // plain field lists for the OloHeaderTool field parser.
    [[nodiscard]] inline WeatherPreset MakeDefaultWeatherPreset(WeatherStateId state)
    {
        WeatherPreset p; // Clear-sky baseline (struct defaults)
        switch (state)
        {
            case WeatherStateId::Clear:
                p.CloudCoverage = 0.15f;
                p.CloudDensity = 0.4f;
                p.CloudTypeBlend = 0.7f;
                p.WindSpeed = 2.0f;
                p.WindGustStrength = 0.1f;
                p.WindTurbulence = 0.2f;
                break;
            case WeatherStateId::Overcast:
                p.CloudCoverage = 0.75f;
                p.CloudDensity = 0.7f;
                p.CloudTypeBlend = 0.25f;
                p.CloudWetness = 0.2f;
                p.FogEnabled = true;
                p.FogDensity = 0.003f;
                p.FogColor = glm::vec3(0.6f, 0.63f, 0.68f);
                p.WindSpeed = 4.0f;
                p.WindGustStrength = 0.25f;
                p.WindTurbulence = 0.35f;
                p.SunDimming = 0.8f;
                p.Haze = 1.6f;
                break;
            case WeatherStateId::Rain:
                p.CloudCoverage = 0.85f;
                p.CloudDensity = 0.85f;
                p.CloudTypeBlend = 0.2f;
                p.CloudWetness = 0.7f;
                p.FogEnabled = true;
                p.FogDensity = 0.006f;
                p.FogColor = glm::vec3(0.5f, 0.55f, 0.62f);
                p.WindSpeed = 6.0f;
                p.WindGustStrength = 0.35f;
                p.WindTurbulence = 0.45f;
                p.PrecipitationEnabled = true;
                p.PrecipitationKind = WeatherPrecipitationType::Rain;
                p.PrecipitationIntensity = 0.6f;
                p.SunDimming = 0.92f;
                p.Haze = 1.6f;
                p.WetnessTarget = 0.85f;
                break;
            case WeatherStateId::Storm:
                p.CloudCoverage = 0.97f;
                p.CloudDensity = 1.0f;
                p.CloudTypeBlend = 0.85f; // towering cumulonimbus
                p.CloudWetness = 0.9f;
                p.FogEnabled = true;
                p.FogDensity = 0.009f;
                p.FogColor = glm::vec3(0.42f, 0.45f, 0.52f);
                p.FogHeightFalloff = 0.05f;
                p.WindSpeed = 14.0f;
                p.WindGustStrength = 0.8f;
                p.WindTurbulence = 0.9f;
                p.PrecipitationEnabled = true;
                p.PrecipitationKind = WeatherPrecipitationType::Rain;
                p.PrecipitationIntensity = 1.0f;
                p.SunDimming = 0.97f;
                p.Haze = 2.0f;
                p.WetnessTarget = 1.0f;
                break;
            case WeatherStateId::Snow:
                p.CloudCoverage = 0.85f;
                p.CloudDensity = 0.75f;
                p.CloudTypeBlend = 0.15f;
                p.CloudWetness = 0.25f;
                p.FogEnabled = true;
                p.FogDensity = 0.005f;
                p.FogColor = glm::vec3(0.72f, 0.74f, 0.78f);
                p.WindSpeed = 5.0f;
                p.WindGustStrength = 0.3f;
                p.WindTurbulence = 0.5f;
                p.PrecipitationEnabled = true;
                p.PrecipitationKind = WeatherPrecipitationType::Snow;
                p.PrecipitationIntensity = 0.7f;
                p.SnowAccumulationEnabled = true;
                p.SnowAccumulationRate = 0.02f;
                p.SunDimming = 0.9f;
                p.Haze = 1.6f;
                p.WetnessTarget = 0.15f; // snow reads dry-cold, not rain-slick
                break;
            case WeatherStateId::FogBank:
                p.CloudCoverage = 0.55f;
                p.CloudDensity = 0.5f;
                p.CloudTypeBlend = 0.1f;
                p.FogEnabled = true;
                p.FogDensity = 0.035f;
                p.FogColor = glm::vec3(0.68f, 0.7f, 0.73f);
                p.FogHeightFalloff = 0.25f; // hugs the ground
                p.FogMaxOpacity = 1.0f;
                p.WindSpeed = 1.0f;
                p.WindGustStrength = 0.05f;
                p.WindTurbulence = 0.1f;
                p.SunDimming = 0.85f;
                p.Haze = 3.0f;
                p.WetnessTarget = 0.4f; // dew
                break;
            default:
                break;
        }
        return p;
    }

    // Weather director state (issue #633, Pillar A). SERIALIZED on purpose —
    // unlike the per-tick runtime *StateComponent family (DialogueState…,
    // SpringBoneState…), this component holds the authored weather presets and
    // the persistent current/target state; the issue names it
    // WeatherStateComponent, and only the derived per-tick fields below are
    // OLO_SERIALIZE(Skip)-tagged. WeatherSystem (Atmosphere/WeatherSystem.h)
    // blends CurrentState→TargetState over the transition duration and writes
    // the blended values into the scene-level Wind/Fog/Precipitation/Snow
    // settings plus the cloudscape/lighting inputs each tick.
    struct WeatherStateComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;

        // Persistent state machine. CurrentState is where the blend started
        // (or the settled state); TargetState is where it is heading.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 5)
        WeatherStateId m_CurrentState = WeatherStateId::Clear;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 5)
        WeatherStateId m_TargetState = WeatherStateId::Clear;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 600.0f)
        f32 m_TransitionDuration = 10.0f; // seconds for a full cross-blend

        // Wetness dynamics: rises while rain falls, dries out slowly after.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_WetnessRiseRate = 0.15f; // 1/s toward target while precipitating
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_WetnessDryRate = 0.02f; // 1/s toward dry when precipitation stops

        // Per-state authored presets (nested trivial structs → codegen'd YAML
        // sub-maps; fixed named members instead of a vector so the count can
        // never drift on load).
        WeatherPreset m_PresetClear = MakeDefaultWeatherPreset(WeatherStateId::Clear);
        WeatherPreset m_PresetOvercast = MakeDefaultWeatherPreset(WeatherStateId::Overcast);
        WeatherPreset m_PresetRain = MakeDefaultWeatherPreset(WeatherStateId::Rain);
        WeatherPreset m_PresetStorm = MakeDefaultWeatherPreset(WeatherStateId::Storm);
        WeatherPreset m_PresetSnow = MakeDefaultWeatherPreset(WeatherStateId::Snow);
        WeatherPreset m_PresetFogBank = MakeDefaultWeatherPreset(WeatherStateId::FogBank);

        // ── Derived per-tick outputs (runtime-only; reload at defaults) ──
        // A game module may supply wind independently of camera-local weather.
        OLO_SERIALIZE(Skip)
        bool m_DriveWorldWind = true;
        OLO_SERIALIZE(Skip)
        OLO_PROPERTY()
        f32 m_TransitionProgress = 1.0f; // [0,1]; 1 = settled on TargetState
        OLO_SERIALIZE(Skip)
        OLO_PROPERTY()
        f32 m_Wetness = 0.0f; // [0,1] current global surface wetness
        OLO_SERIALIZE(Skip)
        WeatherPreset m_Blended; // the currently-applied blended values
        // Transition bookkeeping (WeatherSystem-owned): the blend origin is a
        // SNAPSHOT of whatever was applied when the target last changed, so a
        // mid-transition retarget eases from the current look instead of
        // popping; m_PrevTargetSeen detects target edits (from scripts, the
        // inspector, or MCP) without needing a setter API.
        OLO_SERIALIZE(Skip)
        WeatherPreset m_TransitionFrom;
        OLO_SERIALIZE(Skip)
        WeatherStateId m_PrevTargetSeen = WeatherStateId::Clear;
        OLO_SERIALIZE(Skip)
        bool m_BlendedValid = false;

        WeatherStateComponent() = default;
        WeatherStateComponent(const WeatherStateComponent&) = default;

        // Authored fields only: the Skip-tagged runtime fields (m_Blended,
        // wetness, transition bookkeeping) are mutated by WeatherSystem every
        // tick — including them would make the editor's undo change-detection
        // see churn on every frame (the TransformComponent mutable-cache
        // lesson; the editor also opts this type into value comparison via
        // PreferValueComparison).
        auto operator==(const WeatherStateComponent& other) const -> bool
        {
            return m_Enabled == other.m_Enabled &&
                   m_CurrentState == other.m_CurrentState &&
                   m_TargetState == other.m_TargetState &&
                   Math::BitwiseEqual(m_TransitionDuration, other.m_TransitionDuration) &&
                   Math::BitwiseEqual(m_WetnessRiseRate, other.m_WetnessRiseRate) &&
                   Math::BitwiseEqual(m_WetnessDryRate, other.m_WetnessDryRate) &&
                   m_PresetClear == other.m_PresetClear &&
                   m_PresetOvercast == other.m_PresetOvercast &&
                   m_PresetRain == other.m_PresetRain &&
                   m_PresetStorm == other.m_PresetStorm &&
                   m_PresetSnow == other.m_PresetSnow &&
                   m_PresetFogBank == other.m_PresetFogBank;
        }
    };

    // Astronomical time-of-day driver (issue #633, Pillar B). The single
    // authoritative sun source: TimeOfDaySystem (Atmosphere/TimeOfDaySystem.h)
    // computes sun AND moon directions from the simplified ephemeris
    // (Atmosphere/Ephemeris.h, pure math, unit-tested) and drives the scene's
    // first DirectionalLightComponent (direction, colour, intensity — swapped
    // sun↔moon across the horizon; its light from ClearAir) plus the AtmosphereSky bake inputs
    // (day↔night cross-fade, exposure). Replaces the retired
    // ProceduralSkyComponent::m_LinkSunToDirectionalLight and the ephemeral MCP
    // sun override.
    struct TimeOfDayComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;

        // Clock
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 24.0f)
        f32 m_TimeOfDayHours = 10.0f; // [0,24) wall-clock game time
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 1, Max = 365)
        i32 m_DayOfYear = 172; // ~June solstice
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = -90.0f, Max = 90.0f)
        f32 m_LatitudeDegrees = 48.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.1f, Max = 10080.0f)
        f32 m_DayLengthMinutes = 24.0f; // real minutes per 24h game day
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_TimeScale = 1.0f; // extra multiplier on clock advance
        OLO_PROPERTY()
        bool m_Paused = false;
        // Advance the clock during editor (non-play) ticks too. Off by default
        // so scenes don't drift while being authored; scrubbing the inspector
        // slider always works regardless.
        bool m_AdvanceInEditMode = false;
        // Rotates the ephemeris frame around +Y: 0 = north along +Z (sun rises
        // toward +X). Lets authors orient the sun path to their level.
        OLO_SERIALIZE(Clamp, Min = -360.0f, Max = 360.0f)
        f32 m_NorthOffsetDegrees = 0.0f;

        // Lighting drive
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        // The sun's light above the air, in the units of a directional light's
        // intensity. About four fifths of it arrive at noon, and the sky, the fog and
        // the clouds go with it. Times the exposure, 4.4 shows snow in the sun white.
        f32 m_SunIntensityMax = 4.5f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_MoonIntensityMax = 0.12f; // directional-light intensity under a full moon
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_MoonPhase = 0.5f; // synodic fraction: 0 = new, 0.5 = full, 1 = new

        // Night sky (feeds the AtmosphereSky bake; the day's haze and ground come
        // from the scene's ProceduralSkyComponent)
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_SkyExposureNight = 0.35f; // brightness of the whole night sky: far above the real one's, so stars read
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 8.0f)
        f32 m_StarIntensity = 1.0f;
        OLO_SERIALIZE(Clamp, Min = 0.1f, Max = 10.0f)
        f32 m_MoonDiskSize = 1.0f; // multiplier on the nominal lunar angular radius
        // The least game time between two keyframes of the ambient light. The
        // frame blends the two around the clock (TimeOfDaySky, issue #1993), and
        // a fast clock widens the span so bakes come at most every
        // SkyKeyframeSchedule::kMinRealSecondsBetweenBakes of real time. The sky's
        // picture is painted when it has changed visibly, whatever this says.
        OLO_SERIALIZE(Clamp, Min = 0.25f, Max = 240.0f)
        f32 m_RebakeQuantumGameMinutes = 5.0f;

        // A runtime clock can supply the map's handedness along with its time.
        // The default keeps existing scenes in their authored frame.
        OLO_SERIALIZE(Skip)
        bool m_MirrorAzimuth = false;

        // ── Derived per-tick outputs (runtime-only; script-readable) ──
        OLO_SERIALIZE(Skip)
        OLO_PROPERTY()
        glm::vec3 m_SunDirection = glm::vec3(0.0f, 1.0f, 0.0f); // toward sun
        OLO_SERIALIZE(Skip)
        OLO_PROPERTY()
        glm::vec3 m_MoonDirection = glm::vec3(0.0f, -1.0f, 0.0f); // toward moon
        OLO_SERIALIZE(Skip)
        OLO_PROPERTY()
        f32 m_SunElevationDegrees = 0.0f;
        OLO_SERIALIZE(Skip)
        OLO_PROPERTY()
        bool m_IsNight = false;

        TimeOfDayComponent() = default;
        TimeOfDayComponent(const TimeOfDayComponent&) = default;

        // Authored fields only: the Skip-tagged derived outputs (sun/moon
        // directions, elevation, is-night) are rewritten by
        // TimeOfDaySystem::Apply every rendered frame — in BOTH edit and play
        // modes — so a whole-struct compare would report the component
        // changed every frame and spam editor undo (TransformComponent
        // mutable-cache lesson; PreferValueComparison opts into this
        // comparison in the editor).
        auto operator==(const TimeOfDayComponent& other) const -> bool
        {
            // While the edit-mode clock is running (m_AdvanceInEditMode:
            // TimeOfDaySystem::AdvanceClockInEditMode ticks it every editor
            // frame), the clock fields drift between the editor's undo
            // snapshot and its compare — including them would push a spurious
            // undo entry every frame the inspector is open. Excluding them is
            // symmetric/transitive because the three gating bools are compared
            // for equality first.
            const bool clockDrifts = m_Enabled && m_AdvanceInEditMode && !m_Paused;
            return m_Enabled == other.m_Enabled &&
                   m_Paused == other.m_Paused &&
                   m_AdvanceInEditMode == other.m_AdvanceInEditMode &&
                   (clockDrifts ||
                    (m_DayOfYear == other.m_DayOfYear &&
                     Math::BitwiseEqual(m_TimeOfDayHours, other.m_TimeOfDayHours))) &&
                   Math::BitwiseEqual(m_LatitudeDegrees, other.m_LatitudeDegrees) &&
                   Math::BitwiseEqual(m_DayLengthMinutes, other.m_DayLengthMinutes) &&
                   Math::BitwiseEqual(m_TimeScale, other.m_TimeScale) &&
                   Math::BitwiseEqual(m_NorthOffsetDegrees, other.m_NorthOffsetDegrees) &&
                   Math::BitwiseEqual(m_SunIntensityMax, other.m_SunIntensityMax) &&
                   Math::BitwiseEqual(m_MoonIntensityMax, other.m_MoonIntensityMax) &&
                   Math::BitwiseEqual(m_MoonPhase, other.m_MoonPhase) &&
                   Math::BitwiseEqual(m_SkyExposureNight, other.m_SkyExposureNight) &&
                   Math::BitwiseEqual(m_StarIntensity, other.m_StarIntensity) &&
                   Math::BitwiseEqual(m_MoonDiskSize, other.m_MoonDiskSize) &&
                   Math::BitwiseEqual(m_RebakeQuantumGameMinutes, other.m_RebakeQuantumGameMinutes);
        }
    };

    // Raymarched volumetric cloudscape (issue #633, Pillar C). The density
    // field is two-layer stratus↔cumulus driven by a weather-map texture
    // (authored via m_WeatherMapHandle or procedural when 0) and Perlin-Worley
    // noise; the render pass raymarches it at half resolution with temporal
    // reprojection and composites before the fog pass. Coverage/type/wetness
    // are overridden by the weather director's blended preset when a
    // WeatherStateComponent is enabled in the scene.
    struct CloudscapeComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;

        // Vertical placement (meters above world origin)
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 20000.0f)
        f32 m_LayerBottom = 1500.0f;
        OLO_SERIALIZE(Clamp, Min = 100.0f, Max = 30000.0f)
        f32 m_LayerTop = 4000.0f; // system enforces > m_LayerBottom at use

        // Field shaping (base values; weather director overrides when enabled)
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_Coverage = 0.35f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_Density = 1.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_TypeBlend = 0.5f; // 0 = stratus, 1 = cumulus
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_ErosionStrength = 0.5f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 8.0f)
        f32 m_WindAnimationScale = 1.0f; // multiplies the WindSystem field's advection

        // Weather map: RGBA8 2D texture, R = coverage, G = type, B = wetness.
        // 0 = generate procedurally from the noise stack.
        AssetHandle m_WeatherMapHandle = 0;
        // World extent one texture repeat covers. 12 km puts individual
        // weather features at ~3 km — tuned live (issue #633): at the
        // original 30 km a narrow camera sits entirely inside one coverage
        // blob and the sky reads as a uniform veil instead of a cloud FIELD.
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 200.0f)
        f32 m_WeatherMapScaleKm = 12.0f;

        // Raymarch quality
        OLO_SERIALIZE(Clamp, Min = 16, Max = 128)
        i32 m_MaxSteps = 64;
        OLO_SERIALIZE(Clamp, Min = 2, Max = 12)
        i32 m_LightSteps = 6; // cone samples toward the sun per march step

        // Lighting
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_SunLightScale = 1.0f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_AmbientScale = 1.0f; // scales the sky-IBL ambient term
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_MultiScatterStrength = 0.5f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 0.95f)
        f32 m_PhaseG = 0.6f; // Henyey-Greenstein anisotropy (forward lobe)
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 2.0f)
        f32 m_PowderStrength = 1.0f;

        // Ground shadows (top-down transmittance map multiplied into the
        // directional light — see PBRCommon cloud-shadow helper)
        OLO_PROPERTY()
        bool m_CastCloudShadows = true;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_ShadowStrength = 0.8f;
        OLO_SERIALIZE(Clamp, Min = 500.0f, Max = 50000.0f)
        f32 m_ShadowMapWorldSize = 8000.0f; // world extent covered, centered on camera

        // Volumetric SELF-shadowing (issue #723): the cloud cascade of the
        // shared volumetric shadow map darkens the clouds' OWN undersides,
        // where m_CastCloudShadows above darkens the scene beneath them. The
        // raymarch's per-sample light cone only reaches 1400 m, so without this
        // the interior of a thick deck is lit exactly like its top.
        OLO_PROPERTY()
        bool m_VolumetricSelfShadow = true;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_VolumetricSelfShadowStrength = 1.0f;
        // Larger than the visible layer patch on purpose: at a low sun the
        // light path into a sample leaves the window sideways long before it
        // leaves vertically.
        OLO_SERIALIZE(Clamp, Min = 1000.0f, Max = 60000.0f)
        f32 m_VolumetricSelfShadowExtent = 12000.0f;

        // Temporal reprojection history feedback (0 = fresh every frame)
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 0.98f)
        f32 m_TemporalBlend = 0.9f;

        // Tint the sky cubemap bake (and therefore IBL/SSR/water reflections)
        // with the cloud layer so reflective surfaces see the cloudscape.
        bool m_AffectIBL = true;

        CloudscapeComponent() = default;
        CloudscapeComponent(const CloudscapeComponent&) = default;

        // Member-wise, not whole-object Math::BitwiseEqual: the struct has
        // padding (bool → f32 alignment gaps), so a memcmp would compare
        // indeterminate padding bytes (SonarCloud cpp:S5000 — the
        // PerceptibleComponent precedent). Floats compare bitwise per rule 2;
        // the AssetHandle goes through u64 to dodge the UUID C2666 footgun.
        auto operator==(const CloudscapeComponent& other) const -> bool
        {
            return m_Enabled == other.m_Enabled &&
                   Math::BitwiseEqual(m_LayerBottom, other.m_LayerBottom) &&
                   Math::BitwiseEqual(m_LayerTop, other.m_LayerTop) &&
                   Math::BitwiseEqual(m_Coverage, other.m_Coverage) &&
                   Math::BitwiseEqual(m_Density, other.m_Density) &&
                   Math::BitwiseEqual(m_TypeBlend, other.m_TypeBlend) &&
                   Math::BitwiseEqual(m_ErosionStrength, other.m_ErosionStrength) &&
                   Math::BitwiseEqual(m_WindAnimationScale, other.m_WindAnimationScale) &&
                   static_cast<u64>(m_WeatherMapHandle) == static_cast<u64>(other.m_WeatherMapHandle) &&
                   Math::BitwiseEqual(m_WeatherMapScaleKm, other.m_WeatherMapScaleKm) &&
                   m_MaxSteps == other.m_MaxSteps &&
                   m_LightSteps == other.m_LightSteps &&
                   Math::BitwiseEqual(m_SunLightScale, other.m_SunLightScale) &&
                   Math::BitwiseEqual(m_AmbientScale, other.m_AmbientScale) &&
                   Math::BitwiseEqual(m_MultiScatterStrength, other.m_MultiScatterStrength) &&
                   Math::BitwiseEqual(m_PhaseG, other.m_PhaseG) &&
                   Math::BitwiseEqual(m_PowderStrength, other.m_PowderStrength) &&
                   m_CastCloudShadows == other.m_CastCloudShadows &&
                   Math::BitwiseEqual(m_ShadowStrength, other.m_ShadowStrength) &&
                   Math::BitwiseEqual(m_ShadowMapWorldSize, other.m_ShadowMapWorldSize) &&
                   m_VolumetricSelfShadow == other.m_VolumetricSelfShadow &&
                   Math::BitwiseEqual(m_VolumetricSelfShadowStrength, other.m_VolumetricSelfShadowStrength) &&
                   Math::BitwiseEqual(m_VolumetricSelfShadowExtent, other.m_VolumetricSelfShadowExtent) &&
                   Math::BitwiseEqual(m_TemporalBlend, other.m_TemporalBlend) &&
                   m_AffectIBL == other.m_AffectIBL;
        }
    };

    // Light probe component for a single standalone probe
    struct LightProbeComponent
    {
        OLO_PROPERTY()
        f32 m_InfluenceRadius = 10.0f;
        OLO_PROPERTY()
        f32 m_Intensity = 1.0f;
        OLO_PROPERTY()
        bool m_Active = true;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;
        // Baked L2 SH (9 vec3). The engine PERSISTS this (see SceneSerializer.cpp) rather than
        // rebaking on load, so reflection must serialize it too — reflection emits it as a nested
        // SHCoefficients:{Coefficients:[...]} sub-map (vs the engine's flat sequence), a structural
        // difference, NOT a drop. (Verified via the exhaustive audit, which caught an earlier
        // incorrect Skip here as a data-loss regression.)
        SHCoefficients m_SHCoefficients{};

        LightProbeComponent() = default;
        LightProbeComponent(const LightProbeComponent&) = default;

        auto operator==(const LightProbeComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(LightProbeComponent) == 120, "LightProbeComponent must have no padding: see BitwiseEqualLayoutTest");

    // Light probe volume for grid-based global illumination
    struct LightProbeVolumeComponent
    {
        // GI update mode (issue #632). Baked = offline SH bake, static upload
        // (the pre-#632 behavior, default so existing scenes are unchanged).
        // Realtime = DDGI hit-point-cache relighting (see
        // docs/adr/0007-ddgi-hit-point-cache-gather.md). Hybrid = baked SH
        // while DDGI capture coverage converges, then DDGI (scalar blend by
        // captured-probe fraction); baked SH stays the fallback when DDGI is
        // disabled by renderer settings.
        enum class Mode : u8
        {
            Baked = 0,
            Realtime = 1,
            Hybrid = 2
        };

        OLO_PROPERTY(Set = "comp.m_BoundsMin = {v}; comp.m_Dirty = true")
        glm::vec3 m_BoundsMin = glm::vec3(-10.0f);
        OLO_PROPERTY(Set = "comp.m_BoundsMax = {v}; comp.m_Dirty = true")
        glm::vec3 m_BoundsMax = glm::vec3(10.0f);
        glm::ivec3 m_Resolution = glm::ivec3(4, 2, 4);
        OLO_SERIALIZE(Clamp, Min = 0.01f)
        OLO_PROPERTY(Set = "comp.m_Spacing = {v}; comp.m_Dirty = true")
        f32 m_Spacing = 5.0f;
        OLO_PROPERTY(Set = "comp.m_Intensity = {v}; comp.m_Dirty = true")
        f32 m_Intensity = 1.0f;
        OLO_PROPERTY(Set = "comp.m_Active = {v}; comp.m_Dirty = true")
        bool m_Active = true;
        OLO_SERIALIZE(Skip)
        bool m_Dirty = true;
        OLO_SERIALIZE(Skip)
        bool m_ShowDebugProbes = false;
        AssetHandle m_BakedDataAsset = 0;

        // --- Realtime DDGI fields (issue #632) ---
        OLO_PROPERTY(Name = "Mode", Type = "int", Get = "static_cast<int>(comp.m_Mode)", Set = "comp.m_Mode = static_cast<LightProbeVolumeComponent::Mode>({v}); comp.m_Dirty = true")
        Mode m_Mode = Mode::Baked;
        // Angular resolution of the per-probe hit-point cache — the cached-
        // gather equivalent of DDGI's rays-per-probe. Snapped to 64 (8x8),
        // 256 (16x16), or 1024 (32x32) octahedral texels.
        OLO_PROPERTY(Set = "comp.m_RaysPerProbe = {v}; comp.m_Dirty = true")
        i32 m_RaysPerProbe = 256;
        // Temporal EMA history weight for irradiance/visibility blending.
        // 0 = no history (instant, may pop), 0.98 = max smoothing. The input
        // is noise-free (fixed cached directions), so this only smooths
        // lighting changes and bounce propagation — 0.9 converges in ~10
        // frames (vs RTXGI's 0.97 needed to filter stochastic ray noise).
        OLO_PROPERTY(Set = "comp.m_Hysteresis = {v}; comp.m_Dirty = true")
        f32 m_Hysteresis = 0.9f;
        // Probes (re)captured per frame (mini-G-buffer rasterization budget).
        // Never-captured probes are prioritized; a fraction of the budget
        // continuously re-captures the oldest probes so moved static geometry
        // heals (Lumen's refresh-fraction idea).
        OLO_PROPERTY(Set = "comp.m_ProbeCaptureBudget = {v}; comp.m_Dirty = true")
        i32 m_ProbeCaptureBudget = 4;
        // Probes relit per frame. 0 = relight every active probe each frame
        // (the default — lighting responds within one frame); > 0 bounds the
        // per-frame relight cost on very large grids via round-robin.
        OLO_PROPERTY(Set = "comp.m_RelightBudget = {v}; comp.m_Dirty = true")
        i32 m_RelightBudget = 0;
        // Sampler self-shadow bias scale (JCGT 2021 form: the shading point
        // is offset by (0.2*N + 0.8*V) * 0.75 * minAxialSpacing * this).
        OLO_PROPERTY(Set = "comp.m_SelfShadowBias = {v}; comp.m_Dirty = true")
        f32 m_SelfShadowBias = 0.3f;

        [[nodiscard]] i32 GetTotalProbeCount() const noexcept
        {
            return m_Resolution.x * m_Resolution.y * m_Resolution.z;
        }

        [[nodiscard]] glm::vec3 WorldToGrid(const glm::vec3& worldPos) const
        {
            constexpr f32 epsilon = 1e-6f;
            glm::vec3 const extent = glm::max(m_BoundsMax - m_BoundsMin, glm::vec3(epsilon));
            glm::vec3 const normalized = (worldPos - m_BoundsMin) / extent;
            return normalized * glm::vec3(m_Resolution - glm::ivec3(1));
        }

        [[nodiscard]] i32 GridIndex(i32 x, i32 y, i32 z) const noexcept
        {
            return z * m_Resolution.y * m_Resolution.x + y * m_Resolution.x + x;
        }

        LightProbeVolumeComponent() = default;
        LightProbeVolumeComponent(const LightProbeVolumeComponent&) = default;

        // m_Dirty is set transiently by the property setters above and cleared
        // by the bake pipeline; it is not authored data and not persisted by
        // SceneSerializer. Including it in equality would make any bake / edit
        // cycle look like an authored change to undo and scene-equality
        // consumers. Compare the persisted fields field-wise instead — floats
        // via Math::BitwiseEqual per cpp-coding-quality §2a, the asset handle
        // via u64 to dodge UUID's C2666 ambiguity.
        auto operator==(const LightProbeVolumeComponent& other) const -> bool
        {
            return Math::BitwiseEqual(m_BoundsMin, other.m_BoundsMin) && Math::BitwiseEqual(m_BoundsMax, other.m_BoundsMax) && m_Resolution == other.m_Resolution && Math::BitwiseEqual(m_Spacing, other.m_Spacing) && Math::BitwiseEqual(m_Intensity, other.m_Intensity) && m_Active == other.m_Active && m_ShowDebugProbes == other.m_ShowDebugProbes && static_cast<u64>(m_BakedDataAsset) == static_cast<u64>(other.m_BakedDataAsset) && m_Mode == other.m_Mode && m_RaysPerProbe == other.m_RaysPerProbe && Math::BitwiseEqual(m_Hysteresis, other.m_Hysteresis) && m_ProbeCaptureBudget == other.m_ProbeCaptureBudget && m_RelightBudget == other.m_RelightBudget && Math::BitwiseEqual(m_SelfShadowBias, other.m_SelfShadowBias);
        }
    };

    // Local reflection probe — captures the scene from a probe position into a
    // cubemap + IBL chain, overrides the global EnvironmentMapComponent IBL
    // when the camera is inside the influence sphere. Indoor surfaces get the
    // indoor reflection instead of leaking the outdoor sky.
    //
    // Bake is editor-driven via SceneHierarchyPanel; the captured EnvironmentMap
    // lives only in memory (m_BakedEnvironment is not persisted by SceneSerializer
    // or SaveGameComponentSerializer — re-bake after load).
    struct ReflectionProbeComponent
    {
        OLO_SERIALIZE(Clamp, Min = 0.01f)
        OLO_PROPERTY()
        f32 m_InfluenceRadius = 10.0f;
        OLO_PROPERTY()
        f32 m_BlendDistance = 1.0f;
        OLO_PROPERTY()
        u32 m_Resolution = 256;
        OLO_PROPERTY()
        f32 m_Intensity = 1.0f;
        OLO_PROPERTY()
        bool m_Active = true;

        // Runtime (not serialized — captured cubemap + IBL chain is regenerated by
        // editor "Bake" action; survives a scene save/load cycle only as a flag to
        // re-bake on next interactive request).
        OLO_SERIALIZE(Skip)
        Ref<EnvironmentMap> m_BakedEnvironment;
        OLO_SERIALIZE(Skip)
        bool m_NeedsBake = true;

        ReflectionProbeComponent() = default;
        ReflectionProbeComponent(const ReflectionProbeComponent&) = default;

        // m_NeedsBake is transient state (set by edits, cleared by bake) — not
        // included in equality, matching the m_Dirty pattern on
        // LightProbeVolumeComponent. Pointer-compare m_BakedEnvironment so a
        // re-bake (new EnvironmentMap instance) reads as a real change.
        auto operator==(const ReflectionProbeComponent& other) const -> bool
        {
            return Math::BitwiseEqual(m_InfluenceRadius, other.m_InfluenceRadius) && Math::BitwiseEqual(m_BlendDistance, other.m_BlendDistance) && m_Resolution == other.m_Resolution && Math::BitwiseEqual(m_Intensity, other.m_Intensity) && m_Active == other.m_Active && m_BakedEnvironment.Raw() == other.m_BakedEnvironment.Raw();
        }
    };

    // Entity relationship component for parent-child hierarchies (Hazel-style)
    struct RelationshipComponent
    {
        // UUID{} generates an identity; a relationship starts at the root.
        UUID m_ParentHandle{ 0 };
        TArray<UUID> m_Children;

        RelationshipComponent() = default;
        RelationshipComponent(const RelationshipComponent&) = default;
        RelationshipComponent(RelationshipComponent&&) = default;
        RelationshipComponent& operator=(const RelationshipComponent&) = default;
        RelationshipComponent& operator=(RelationshipComponent&&) = default;
        explicit RelationshipComponent(UUID parent) : m_ParentHandle(parent) {}

        // Manual operator== — UUID's implicit u64 conversion makes defaulted
        // operator== ambiguous (C2666). Compare via u64 explicitly.
        auto operator==(const RelationshipComponent& other) const -> bool
        {
            if (static_cast<u64>(m_ParentHandle) != static_cast<u64>(other.m_ParentHandle))
                return false;
            if (m_Children.Num() != other.m_Children.Num())
                return false;
            for (i32 i = 0; i < m_Children.Num(); ++i)
            {
                if (static_cast<u64>(m_Children[i]) != static_cast<u64>(other.m_Children[i]))
                    return false;
            }
            return true;
        }
    };

    // Follow a BONE of the parent's skeleton (issue #1533). An entity that is a
    // child (RelationshipComponent) of an entity carrying a SkeletonComponent
    // composes its world matrix as
    //
    //     world = parentWorld * skeleton.m_GlobalTransforms[bone] * local
    //
    // instead of parentWorld * local: its own TransformComponent is an offset in
    // the bone's model-space frame, and its descendants compose on top as usual.
    //
    // It exists because a skinned character has no bone ENTITIES — the pose lives
    // in the Skeleton behind AnimationStateComponent + SkeletonComponent — so
    // nothing could ride a bone, and only ClothComponent had a private attachment.
    // An eye has to be its own entity (SkinOcularSurface.h reads each eye's
    // optical axis from its model matrix), so it needs this to follow the head.
    //
    // The bone is resolved BY NAME against the parent's skeleton, and
    // Scene::PropagateWorldTransforms caches the index per (skeleton, name). An
    // attachment that cannot resolve — no parent, a parent without a skeleton,
    // an empty or unknown bone name, or m_Enabled == false — composes
    // parent-relative instead and SAYS SO: one warning per (entity, reason) in the
    // log, and the reason in the inspector (Scene::ResolveBoneAttachment).
    //
    // Deliberately not C#-annotated, matching RelationshipComponent and
    // ClothComponent's attachment fields; Lua exposes both fields.
    struct BoneAttachmentComponent
    {
        std::string m_BoneName;
        bool m_Enabled = true;

        BoneAttachmentComponent() = default;
        explicit BoneAttachmentComponent(std::string boneName) : m_BoneName(std::move(boneName)) {}

        auto operator==(const BoneAttachmentComponent&) const -> bool = default;
    };

    // Transient per-frame component — the composed parent-chain world matrix,
    // written once per tick by Scene::PropagateWorldTransforms() in a flat,
    // depth-sorted sweep (issue #499). NOT serialized: it's purely derived from
    // TransformComponent + RelationshipComponent and is rebuilt every frame, the
    // same runtime-only discipline as UIResolvedRectComponent above.
    struct WorldTransformComponent
    {
        glm::mat4 WorldMatrix{ 1.0f };

        WorldTransformComponent() = default;
        explicit WorldTransformComponent(const glm::mat4& worldMatrix) : WorldMatrix(worldMatrix) {}
        WorldTransformComponent(const WorldTransformComponent&) = default;
    };

    // ── UI Components ────────────────────────────────────────────────────

    enum class UICanvasRenderMode : u8
    {
        ScreenSpaceOverlay = 0,
        WorldSpace
    };

    enum class UICanvasScaleMode : u8
    {
        ConstantPixelSize = 0,
        ScaleWithScreenSize
    };

    struct UICanvasComponent
    {
        UICanvasRenderMode m_RenderMode = UICanvasRenderMode::ScreenSpaceOverlay;
        UICanvasScaleMode m_ScaleMode = UICanvasScaleMode::ConstantPixelSize;
        OLO_PROPERTY()
        i32 m_SortOrder = 0;
        glm::vec2 m_ReferenceResolution = { 1920.0f, 1080.0f };

        UICanvasComponent() = default;
        UICanvasComponent(const UICanvasComponent&) = default;

        auto operator==(const UICanvasComponent&) const -> bool = default;
    };

    struct UIRectTransformComponent
    {
        OLO_PROPERTY()
        glm::vec2 m_AnchorMin = { 0.5f, 0.5f };
        OLO_PROPERTY()
        glm::vec2 m_AnchorMax = { 0.5f, 0.5f };
        OLO_PROPERTY()
        glm::vec2 m_AnchoredPosition = { 0.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec2 m_SizeDelta = { 100.0f, 100.0f };
        OLO_PROPERTY()
        glm::vec2 m_Pivot = { 0.5f, 0.5f };
        OLO_PROPERTY()
        f32 m_Rotation = 0.0f;
        OLO_PROPERTY()
        glm::vec2 m_Scale = { 1.0f, 1.0f };

        UIRectTransformComponent() = default;
        UIRectTransformComponent(const UIRectTransformComponent&) = default;

        auto operator==(const UIRectTransformComponent&) const -> bool = default;
    };

    // Transient per-frame component — resolved screen-pixel rect, NOT serialized
    struct UIResolvedRectComponent
    {
        glm::vec2 m_Position = { 0.0f, 0.0f }; // Top-left corner in pixels
        glm::vec2 m_Size = { 0.0f, 0.0f };     // Width/height in pixels
        // Pixels per canvas unit: 1 for ConstantPixelSize, the reference-to-viewport
        // factor for ScaleWithScreenSize. Widgets scale their own pixel metrics (font
        // size, dropdown item height) by it so content scales with the rect.
        f32 m_Scale = 1.0f;
        // The part of the rect the scroll views above it show, in pixels. Only read while
        // m_Clipped: a view cuts some of the rect off, so drawing and hit tests stop there.
        glm::vec2 m_VisibleMin = { 0.0f, 0.0f };
        glm::vec2 m_VisibleMax = { 0.0f, 0.0f };
        bool m_Clipped = false;
        // Under a scroll view: what all the views above it show, in pixels, whether or not they cut
        // this rect. What hangs out of the rect (a dropdown's list) stops there.
        bool m_InScrollView = false;
        glm::vec2 m_ViewMin = { 0.0f, 0.0f };
        glm::vec2 m_ViewMax = { 0.0f, 0.0f };

        [[nodiscard]] bool IsVisible() const
        {
            return !m_Clipped || (m_VisibleMax.x > m_VisibleMin.x && m_VisibleMax.y > m_VisibleMin.y);
        }

        UIResolvedRectComponent() = default;
        UIResolvedRectComponent(const UIResolvedRectComponent&) = default;

        auto operator==(const UIResolvedRectComponent&) const -> bool = default;
    };

    enum class UITextAlignment : u8
    {
        TopLeft = 0,
        TopCenter,
        TopRight,
        MiddleLeft,
        MiddleCenter,
        MiddleRight,
        BottomLeft,
        BottomCenter,
        BottomRight
    };

    enum class UIButtonState : u8
    {
        Normal = 0,
        Hovered,
        Pressed,
        Disabled
    };

    // What a panel or button is cut to (UIShapes, Renderer2D_UI.glsl). Scenes and saves hold the
    // numbers: append only. "Corners" are m_CornerRadii clockwise from the top left, "edges" are
    // m_CornerRadii read as the top, right, bottom and left edge, "size" is m_OutlineSize.
    enum class UIOutline : u8
    {
        Rounded = 0, // rounded corners
        Notched,     // corners bitten out in a quarter circle
        Cut,         // corners cut off straight
        ArrowRight,  // the right edge drawn out to a point, size deep; every corner rounded by the first
        ArrowLeft,   // the same on the left
        Pennant,     // the right edge cut in to a point, size deep
        Triangle,    // standing on its long edge; every corner rounded by the first
        Diamond,     // standing on a corner
        Ellipse,     // a circle in a square rect
        Arc,         // a ring, size thick, or the part of it m_OutlineAngles gives
        Needle,      // a pointer from the middle of the rect, size thick at its root
        Line,        // from the top left to the bottom right, size thick, with round ends
        Arched,      // the upper edge rises to an arch in the middle, size high
        Gabled,      // the upper edge rises to a ridge in the middle, size high
        Scalloped,   // edges end in half circles about size wide, as deep as the edge's number
        Perforated,  // edges bitten by circles about size apart, their radius the edge's number
        Torn,        // edges torn as deep as the edge's number, in waves about size long
        Tag          // a label for a string: corners cut like Cut, a hole size across near the left end
    };

    struct UIImageComponent
    {
        OLO_SERIALIZE(TextureSRGB)
        Ref<Texture2D> m_Texture = nullptr;
        OLO_PROPERTY()
        glm::vec4 m_Color = { 1.0f, 1.0f, 1.0f, 1.0f };
        // 9-slice border insets (left, right, top, bottom) in pixels
        glm::vec4 m_BorderInsets = { 0.0f, 0.0f, 0.0f, 0.0f };

        OLO_PROPERTY(Name = "IconName", Type = "string")
        std::string m_IconName;

        UIImageComponent() = default;
        UIImageComponent(const UIImageComponent&) = default;

        auto operator==(const UIImageComponent&) const -> bool = default;
    };

    struct UIPanelComponent
    {
        OLO_PROPERTY()
        glm::vec4 m_BackgroundColor = { 0.2f, 0.2f, 0.2f, 1.0f };
        OLO_SERIALIZE(TextureSRGB)
        Ref<Texture2D> m_BackgroundTexture = nullptr;

        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        glm::vec4 m_CornerRadii{ 0.0f };
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_BorderWidth = 0.0f;
        OLO_PROPERTY()
        glm::vec4 m_BorderColor{ 1.0f };
        OLO_PROPERTY()
        bool m_DashedBorder = false;
        OLO_PROPERTY()
        bool m_Gradient = false;
        OLO_PROPERTY()
        glm::vec4 m_GradientEnd{ 1.0f };
        OLO_PROPERTY()
        glm::vec2 m_ShadowOffset{ 0.0f };
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_ShadowBlur = 0.0f;
        OLO_PROPERTY()
        glm::vec4 m_ShadowColor{ 0.0f };
        OLO_PROPERTY()
        bool m_Pill = false;

        // How the outline is cut (UIOutline says what m_CornerRadii and these mean for it).
        OLO_SERIALIZE(Reject, Min = 0, Max = 17)
        OLO_PROPERTY(Name = "Outline", Type = "int", Get = "static_cast<int>(comp.m_Outline)", Set = "if ({v} >= 0 && {v} <= 17) comp.m_Outline = static_cast<UIOutline>({v})")
        UIOutline m_Outline = UIOutline::Rounded;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_OutlineSize = 0.0f;
        // Degrees clockwise from twelve o'clock: an arc's start and sweep. A needle's angle and
        // its tail as a share of its length.
        OLO_PROPERTY()
        glm::vec2 m_OutlineAngles{ 0.0f };
        // A painted line that follows the outline m_LineInset inside it.
        OLO_PROPERTY()
        glm::vec4 m_LineColor{ 0.0f };
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_LineWidth = 0.0f;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_LineInset = 0.0f;
        // 0 to 1: light on the upper part, shade on the lower and a glint on edges facing up.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 1)
        OLO_PROPERTY()
        f32 m_Sheen = 0.0f;
        // The plate's thickness, seen under its lower edge. A pressed button sinks by it.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_Depth = 0.0f;
        // Diagonal strokes in m_LineColor, this far apart. Negative slants them the other way.
        OLO_SERIALIZE(Clamp, Min = -4096, Max = 4096)
        OLO_PROPERTY()
        f32 m_Hatch = 0.0f;
        // The gradient runs from the middle to the edge instead of down.
        OLO_PROPERTY()
        bool m_Radial = false;

        // m_BackgroundTexture repeats every m_TextureTile units inside the outline, multiplied by the
        // background. 0 stretches it over the whole rect, without an outline.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_TextureTile = 0.0f;

        UIPanelComponent() = default;
        UIPanelComponent(const UIPanelComponent&) = default;

        auto operator==(const UIPanelComponent&) const -> bool = default;
    };

    struct UITextComponent
    {
        OLO_PROPERTY(Name = "Text", Type = "string")
        std::string m_Text;
        Ref<Font> m_FontAsset = Font::GetDefault();
        OLO_PROPERTY()
        f32 m_FontSize = 24.0f;
        OLO_PROPERTY()
        glm::vec4 m_Color = { 1.0f, 1.0f, 1.0f, 1.0f };
        OLO_SERIALIZE(Reject, Min = 0, Max = 8)
        OLO_PROPERTY(Name = "Alignment", Type = "int", Get = "static_cast<int>(comp.m_Alignment)", Set = "if ({v} >= 0 && {v} <= 8) comp.m_Alignment = static_cast<UITextAlignment>({v})")
        UITextAlignment m_Alignment = UITextAlignment::MiddleCenter;
        OLO_PROPERTY()
        f32 m_Kerning = 0.0f;
        OLO_PROPERTY()
        f32 m_LineSpacing = 0.0f;
        // Lines break at the rect's width, at the size the player's text scale draws them.
        OLO_PROPERTY()
        bool m_WordWrap = false;

        UITextComponent() = default;
        UITextComponent(const UITextComponent&) = default;

        auto operator==(const UITextComponent&) const -> bool = default;
    };

    struct UIButtonComponent
    {
        OLO_PROPERTY()
        glm::vec4 m_NormalColor = { 0.3f, 0.3f, 0.3f, 1.0f };
        OLO_PROPERTY()
        glm::vec4 m_HoveredColor = { 0.4f, 0.4f, 0.4f, 1.0f };
        OLO_PROPERTY()
        glm::vec4 m_PressedColor = { 0.2f, 0.2f, 0.2f, 1.0f };
        OLO_PROPERTY()
        glm::vec4 m_DisabledColor = { 0.15f, 0.15f, 0.15f, 0.5f };
        OLO_PROPERTY()
        bool m_Interactable = true;

        // Runtime state — not serialized (scripts can still read/write it via
        // OLO_PROPERTY; OLO_SERIALIZE(Skip) keeps it out of scene YAML).
        OLO_SERIALIZE(Skip)
        OLO_PROPERTY(Name = "State", Type = "int", Get = "static_cast<int>(comp.m_State)", Set = "comp.m_State = static_cast<UIButtonState>({v})")
        UIButtonState m_State = UIButtonState::Normal;

        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        glm::vec4 m_CornerRadii{ 0.0f };
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_BorderWidth = 0.0f;
        OLO_PROPERTY()
        glm::vec4 m_BorderColor{ 1.0f };
        OLO_PROPERTY()
        bool m_DashedBorder = false;
        OLO_PROPERTY()
        bool m_Gradient = false;
        OLO_PROPERTY()
        glm::vec4 m_GradientEnd{ 1.0f };
        OLO_PROPERTY()
        glm::vec2 m_ShadowOffset{ 0.0f };
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_ShadowBlur = 0.0f;
        OLO_PROPERTY()
        glm::vec4 m_ShadowColor{ 0.0f };
        OLO_PROPERTY()
        bool m_Pill = false;
        OLO_PROPERTY()
        bool m_Selected = false;
        OLO_PROPERTY()
        glm::vec4 m_SelectedColor = { 0.2f, 0.5f, 0.8f, 1.0f };
        OLO_PROPERTY()
        bool m_DisabledDashed = true;

        // How the outline is cut (UIOutline says what m_CornerRadii and these mean for it).
        OLO_SERIALIZE(Reject, Min = 0, Max = 17)
        OLO_PROPERTY(Name = "Outline", Type = "int", Get = "static_cast<int>(comp.m_Outline)", Set = "if ({v} >= 0 && {v} <= 17) comp.m_Outline = static_cast<UIOutline>({v})")
        UIOutline m_Outline = UIOutline::Rounded;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_OutlineSize = 0.0f;
        // Degrees clockwise from twelve o'clock: an arc's start and sweep. A needle's angle and
        // its tail as a share of its length.
        OLO_PROPERTY()
        glm::vec2 m_OutlineAngles{ 0.0f };
        // A painted line that follows the outline m_LineInset inside it.
        OLO_PROPERTY()
        glm::vec4 m_LineColor{ 0.0f };
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_LineWidth = 0.0f;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_LineInset = 0.0f;
        // 0 to 1: light on the upper part, shade on the lower and a glint on edges facing up.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 1)
        OLO_PROPERTY()
        f32 m_Sheen = 0.0f;
        // The plate's thickness, seen under its lower edge. A pressed button sinks by it.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_Depth = 0.0f;
        // Diagonal strokes in m_LineColor, this far apart. Negative slants them the other way.
        OLO_SERIALIZE(Clamp, Min = -4096, Max = 4096)
        OLO_PROPERTY()
        f32 m_Hatch = 0.0f;
        // The gradient runs from the middle to the edge instead of down.
        OLO_PROPERTY()
        bool m_Radial = false;

        UIButtonComponent() = default;
        UIButtonComponent(const UIButtonComponent&) = default;

        auto operator==(const UIButtonComponent&) const -> bool = default;
    };

    enum class UISliderDirection : u8
    {
        LeftToRight = 0,
        RightToLeft,
        TopToBottom,
        BottomToTop
    };

    struct UISliderComponent
    {
        OLO_PROPERTY()
        f32 m_Value = 0.0f;
        OLO_PROPERTY()
        f32 m_MinValue = 0.0f;
        OLO_PROPERTY()
        f32 m_MaxValue = 1.0f;
        UISliderDirection m_Direction = UISliderDirection::LeftToRight;
        glm::vec4 m_BackgroundColor = { 0.15f, 0.15f, 0.15f, 1.0f };
        glm::vec4 m_FillColor = { 0.3f, 0.6f, 1.0f, 1.0f };
        glm::vec4 m_HandleColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        OLO_PROPERTY()
        bool m_Interactable = true;

        // Runtime state — not serialized
        OLO_SERIALIZE(Skip)
        bool m_IsDragging = false;

        UISliderComponent() = default;
        UISliderComponent(const UISliderComponent&) = default;

        auto operator==(const UISliderComponent&) const -> bool = default;
    };

    struct UICheckboxComponent
    {
        OLO_PROPERTY()
        bool m_IsChecked = false;
        glm::vec4 m_UncheckedColor = { 0.2f, 0.2f, 0.2f, 1.0f };
        glm::vec4 m_CheckedColor = { 0.3f, 0.6f, 1.0f, 1.0f };
        glm::vec4 m_CheckmarkColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        OLO_PROPERTY()
        bool m_Interactable = true;

        UICheckboxComponent() = default;
        UICheckboxComponent(const UICheckboxComponent&) = default;

        auto operator==(const UICheckboxComponent&) const -> bool = default;
    };

    enum class UIFillMethod : u8
    {
        Horizontal = 0,
        Vertical
    };

    struct UIProgressBarComponent
    {
        OLO_PROPERTY()
        f32 m_Value = 0.0f;
        OLO_PROPERTY()
        f32 m_MinValue = 0.0f;
        OLO_PROPERTY()
        f32 m_MaxValue = 1.0f;
        OLO_SERIALIZE(Reject, Min = 0, Max = 1)
        OLO_PROPERTY(Name = "FillMethod", Type = "int", Get = "static_cast<int>(comp.m_FillMethod)", Set = "comp.m_FillMethod = static_cast<UIFillMethod>({v})")
        UIFillMethod m_FillMethod = UIFillMethod::Horizontal;
        OLO_PROPERTY()
        glm::vec4 m_BackgroundColor = { 0.15f, 0.15f, 0.15f, 1.0f };
        OLO_PROPERTY()
        glm::vec4 m_FillColor = { 0.3f, 0.8f, 0.3f, 1.0f };

        OLO_SERIALIZE(Clamp, Min = 1, Max = 256)
        OLO_PROPERTY()
        i32 m_Segments = 1;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_SegmentGap = 2.0f;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 4096)
        OLO_PROPERTY()
        f32 m_CornerRadius = 0.0f;
        // Each segment is this icon of the instrument atlas: counted figures, coins or stars.
        OLO_PROPERTY(Name = "SegmentIcon", Type = "string")
        std::string m_SegmentIcon;

        UIProgressBarComponent() = default;
        UIProgressBarComponent(const UIProgressBarComponent&) = default;

        auto operator==(const UIProgressBarComponent&) const -> bool = default;
    };

    // Anchors a UI element's screen position to a world-space entity.
    // During layout resolution, the target entity's world position (+offset) is
    // projected to screen coordinates and used as the UI element's position.
    struct UIWorldAnchorComponent
    {
        UUID m_TargetEntity;
        OLO_PROPERTY()
        glm::vec3 m_WorldOffset = { 0.0f, 2.0f, 0.0f };

        UIWorldAnchorComponent() = default;
        UIWorldAnchorComponent(const UIWorldAnchorComponent&) = default;

        // Manual operator== — UUID's implicit u64 conversion (C2666).
        auto operator==(const UIWorldAnchorComponent& other) const -> bool
        {
            return static_cast<u64>(m_TargetEntity) == static_cast<u64>(other.m_TargetEntity) && Math::BitwiseEqual(m_WorldOffset, other.m_WorldOffset);
        }
    };

    struct UIInputFieldComponent
    {
        OLO_PROPERTY(Name = "Text", Type = "string")
        std::string m_Text;
        OLO_PROPERTY(Name = "Placeholder", Type = "string")
        std::string m_Placeholder = "Enter text...";
        Ref<Font> m_FontAsset = Font::GetDefault();
        OLO_PROPERTY()
        f32 m_FontSize = 24.0f;
        OLO_PROPERTY()
        glm::vec4 m_TextColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 m_PlaceholderColor = { 0.5f, 0.5f, 0.5f, 1.0f };
        glm::vec4 m_BackgroundColor = { 0.15f, 0.15f, 0.15f, 1.0f };
        i32 m_CharacterLimit = 0; // 0 = no limit
        OLO_PROPERTY()
        bool m_Interactable = true;

        // Runtime state — not serialized
        OLO_SERIALIZE(Skip)
        bool m_IsFocused = false;
        OLO_SERIALIZE(Skip)
        i32 m_CursorPosition = 0;

        UIInputFieldComponent() = default;
        UIInputFieldComponent(const UIInputFieldComponent&) = default;

        auto operator==(const UIInputFieldComponent&) const -> bool = default;
    };

    // Complex Widgets ---

    enum class UIScrollDirection : u8
    {
        Vertical = 0,
        Horizontal,
        Both
    };

    // Declarative presentation only. The per-scene cache owns the sort index,
    // recycled row slots, live selection, tooltip and chart geometry.
    struct UIDataComponent
    {
        OLO_PROPERTY(Name = "Source", Type = "string")
        std::string m_Source;
        OLO_PROPERTY(Name = "Columns", Type = "string")
        std::string m_Columns;
        OLO_PROPERTY(Name = "KeyColumn", Type = "string")
        std::string m_KeyColumn;
        OLO_PROPERTY(Name = "Property", Type = "string")
        std::string m_Property;
        OLO_PROPERTY(Name = "FormatKey", Type = "string")
        std::string m_FormatKey;
        OLO_PROPERTY(Name = "Tooltip", Type = "string")
        std::string m_Tooltip;
        OLO_PROPERTY(Name = "Style", Type = "string")
        std::string m_Style;
        OLO_PROPERTY(Name = "Theme", Type = "ulong", Get = "static_cast<u64>(comp.m_Theme)", Set = "comp.m_Theme = AssetHandle({v})")
        AssetHandle m_Theme{ 0 };
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 8, Max = 512)
        i32 m_RowHeight = 24;
        OLO_PROPERTY()
        i32 m_SortColumn = -1;
        OLO_PROPERTY()
        bool m_Descending = false;
        // 0 = no chart, 1 = lines, 2 = bars.
        OLO_PROPERTY()
        OLO_SERIALIZE(Reject, Min = 0, Max = 2)
        i32 m_ChartType = 0;

        auto operator==(const UIDataComponent&) const -> bool = default;
    };

    struct UIScrollViewComponent
    {
        OLO_PROPERTY()
        glm::vec2 m_ScrollPosition = { 0.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec2 m_ContentSize = { 0.0f, 0.0f }; // total scrollable content area
        OLO_PROPERTY(Name = "ScrollDirection", Type = "int", Get = "static_cast<int>(comp.m_ScrollDirection)", Set = "if ({v} >= 0 && {v} <= 2) comp.m_ScrollDirection = static_cast<UIScrollDirection>({v})")
        UIScrollDirection m_ScrollDirection = UIScrollDirection::Vertical;
        OLO_PROPERTY()
        f32 m_ScrollSpeed = 20.0f;
        OLO_PROPERTY()
        bool m_ShowHorizontalScrollbar = false;
        OLO_PROPERTY()
        bool m_ShowVerticalScrollbar = true;
        OLO_PROPERTY()
        glm::vec4 m_ScrollbarColor = { 0.4f, 0.4f, 0.4f, 0.6f };
        // Also the colour behind the whole view.
        OLO_PROPERTY()
        glm::vec4 m_ScrollbarTrackColor = { 0.15f, 0.15f, 0.15f, 0.3f };

        UIScrollViewComponent() = default;
        UIScrollViewComponent(const UIScrollViewComponent&) = default;

        auto operator==(const UIScrollViewComponent&) const -> bool = default;
    };

    struct UIDropdownOption
    {
        FString m_Label;

        auto operator==(const UIDropdownOption&) const -> bool = default;
    };

    // Only an externally allocated UTF-8 string; no address escapes from the option.
    template<>
    struct TIsTriviallyRelocatable<UIDropdownOption>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<FString>;
    };

    struct UIDropdownComponent
    {
        TArray<UIDropdownOption> m_Options;
        OLO_PROPERTY()
        i32 m_SelectedIndex = -1;
        glm::vec4 m_BackgroundColor = { 0.2f, 0.2f, 0.2f, 1.0f };
        glm::vec4 m_HighlightColor = { 0.3f, 0.6f, 1.0f, 1.0f };
        glm::vec4 m_TextColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        Ref<Font> m_FontAsset = Font::GetDefault();
        f32 m_FontSize = 24.0f;
        f32 m_ItemHeight = 30.0f;
        OLO_PROPERTY()
        bool m_Interactable = true;

        // Runtime state — not serialized
        OLO_SERIALIZE(Skip)
        bool m_IsOpen = false;
        OLO_SERIALIZE(Skip)
        i32 m_HoveredIndex = -1;

        UIDropdownComponent() = default;
        UIDropdownComponent(const UIDropdownComponent&) = default;

        auto operator==(const UIDropdownComponent&) const -> bool = default;
    };

    enum class UIGridLayoutStartCorner : u8
    {
        UpperLeft = 0,
        UpperRight,
        LowerLeft,
        LowerRight
    };

    enum class UIGridLayoutAxis : u8
    {
        Horizontal = 0,
        Vertical
    };

    struct UIGridLayoutComponent
    {
        OLO_PROPERTY()
        glm::vec2 m_CellSize = { 100.0f, 100.0f };
        OLO_PROPERTY()
        glm::vec2 m_Spacing = { 5.0f, 5.0f };
        glm::vec4 m_Padding = { 5.0f, 5.0f, 5.0f, 5.0f }; // left, right, top, bottom
        UIGridLayoutStartCorner m_StartCorner = UIGridLayoutStartCorner::UpperLeft;
        UIGridLayoutAxis m_StartAxis = UIGridLayoutAxis::Horizontal;
        OLO_PROPERTY()
        i32 m_ConstraintCount = 0; // 0 = flexible, >0 = fixed columns (Horizontal) or rows (Vertical)

        UIGridLayoutComponent() = default;
        UIGridLayoutComponent(const UIGridLayoutComponent&) = default;

        auto operator==(const UIGridLayoutComponent&) const -> bool = default;
    };

    struct UIToggleComponent
    {
        OLO_PROPERTY()
        bool m_IsOn = false;
        glm::vec4 m_OffColor = { 0.3f, 0.3f, 0.3f, 1.0f };
        glm::vec4 m_OnColor = { 0.3f, 0.8f, 0.3f, 1.0f };
        glm::vec4 m_KnobColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        OLO_PROPERTY()
        bool m_Interactable = true;

        UIToggleComponent() = default;
        UIToggleComponent(const UIToggleComponent&) = default;

        auto operator==(const UIToggleComponent&) const -> bool = default;
    };

    // ── Particle System ──────────────────────────────────────────────────

    struct ParticleSystemComponent
    {
        OLO_PROPERTY(Name = "Playing", Type = "bool", Get = "comp.System.Playing", Set = "comp.System.Playing = {v}")
        OLO_PROPERTY(Name = "Looping", Type = "bool", Get = "comp.System.Looping", Set = "comp.System.Looping = {v}")
        OLO_PROPERTY(Name = "EmissionRate", Type = "float", Get = "comp.System.Emitter.RateOverTime", Set = "comp.System.Emitter.RateOverTime = {v}")
        OLO_PROPERTY(Name = "WindInfluence", Type = "float", Get = "comp.System.WindInfluence", Set = "comp.System.WindInfluence = {v}")
        ParticleSystem System;
        Ref<Texture2D> Texture = nullptr;
        Ref<Mesh> ParticleMesh = nullptr; // Mesh for ParticleRenderMode::Mesh

        // Child particle systems for sub-emitters (each has independent settings)
        TArray<ParticleSystem> ChildSystems;
        TArray<Ref<Texture2D>> ChildTextures;

        ParticleSystemComponent() = default;
        ParticleSystemComponent(const ParticleSystemComponent&) = default;

        // Hand-written, and deliberately NOT value equality of everything the
        // component holds (#1412). This is what DrawComponent's undo tier
        // compares against its snapshot every frame the inspector is open, and
        // the Edit-mode preview simulates these systems every frame, so:
        //   - Systems compare by ParticleSystem::HasSameSettings: authored
        //     settings only, never pool contents, time, RNG or `Playing`.
        //     Comparing simulation state would push a phantom "Property Change"
        //     on every preview frame.
        //   - Texture, ParticleMesh and ChildTextures compare by handle
        //     identity. The component references those assets, it does not own
        //     their contents: reseating a slot is an edit, and undo restores the
        //     previous handle; a change inside the texture is not this
        //     component's to record.
        auto operator==(const ParticleSystemComponent& other) const -> bool
        {
            return System.HasSameSettings(other.System) && Texture == other.Texture &&
                   ParticleMesh == other.ParticleMesh && ChildTextures == other.ChildTextures &&
                   ChildSystems.Num() == other.ChildSystems.Num() &&
                   std::equal(ChildSystems.begin(), ChildSystems.end(), other.ChildSystems.begin(),
                              [](const ParticleSystem& a, const ParticleSystem& b)
                              { return a.HasSameSettings(b); });
        }
    };

    // ── Terrain ──────────────────────────────────────────────────────────

    struct TerrainComponent
    {
        // Serialized properties
        std::string m_HeightmapPath;
        OLO_PROPERTY()
        f32 m_WorldSizeX = 256.0f;
        OLO_PROPERTY()
        f32 m_WorldSizeZ = 256.0f;
        OLO_PROPERTY()
        f32 m_HeightScale = 64.0f;

        // Static collision (serialized). When true, runtime start builds a Jolt
        // HeightFieldShape static body from the terrain's CPU heights so characters,
        // vehicles, and raycasts interact with the surface (issue #428). Default on —
        // terrain without collision is a fall-through gap for any FPS/gameplay scene.
        // Streamed terrains (m_StreamingEnabled) are not yet covered (per-tile bodies
        // are a follow-up); single-tile procedural / flat / heightmap terrains are.
        bool m_CollisionEnabled = true;

        // Procedural generation settings (serialized, used when m_HeightmapPath is empty).
        // Exposed to C#/Lua via OLO_PROPERTY so gameplay scripts can drive procedural
        // world generation at runtime (pick a seed per run, regenerate on a level
        // transition, …). Setting any of these only takes effect once the script also
        // calls Regenerate() (see below) — the params are inputs to the next rebuild.
        OLO_PROPERTY(Name = "ProceduralEnabled")
        bool m_ProceduralEnabled = false;
        OLO_PROPERTY(Name = "Seed")
        i32 m_ProceduralSeed = 42;
        OLO_PROPERTY(Name = "Resolution")
        u32 m_ProceduralResolution = 512;
        OLO_PROPERTY(Name = "Octaves")
        u32 m_ProceduralOctaves = 6;
        OLO_PROPERTY(Name = "Frequency")
        f32 m_ProceduralFrequency = 3.0f;
        OLO_PROPERTY(Name = "Lacunarity")
        f32 m_ProceduralLacunarity = 2.0f;
        OLO_PROPERTY(Name = "Persistence")
        f32 m_ProceduralPersistence = 0.45f;

        // Hydraulic-erosion generation post-pass (serialized). 0 = off (raw noise,
        // unchanged); > 0 runs that many deterministic CPU erosion iterations over
        // the shaped height field during generation (TerrainGenerator::ApplyErosion),
        // carving drainage channels / talus slopes. Like the other procedural
        // params it only takes effect on the next Regenerate()/rebuild.
        OLO_PROPERTY(Name = "ErosionIterations")
        i32 m_ProceduralErosionIterations = 0;

        // Advanced height-field shaping (serialized) — ridged mountains, domain
        // warp, terracing, height redistribution. Defaults are identity, so the
        // base fBm above is unchanged unless these are touched. The scalars live in
        // the nested TerrainHeightShaping struct, which OLO_PROPERTY can't bind
        // directly, so they're flattened onto the component via custom Get/Set
        // expressions that forward to m_HeightShaping.
        OLO_PROPERTY(Name = "RidgeBlend", Type = "float", Get = "comp.m_HeightShaping.RidgeBlend", Set = "comp.m_HeightShaping.RidgeBlend = {v}")
        OLO_PROPERTY(Name = "WarpStrength", Type = "float", Get = "comp.m_HeightShaping.WarpStrength", Set = "comp.m_HeightShaping.WarpStrength = {v}")
        OLO_PROPERTY(Name = "WarpFrequency", Type = "float", Get = "comp.m_HeightShaping.WarpFrequency", Set = "comp.m_HeightShaping.WarpFrequency = {v}")
        OLO_PROPERTY(Name = "TerraceSteps", Type = "uint", Get = "comp.m_HeightShaping.TerraceSteps", Set = "comp.m_HeightShaping.TerraceSteps = {v}")
        OLO_PROPERTY(Name = "TerraceSharpness", Type = "float", Get = "comp.m_HeightShaping.TerraceSharpness", Set = "comp.m_HeightShaping.TerraceSharpness = {v}")
        OLO_PROPERTY(Name = "HeightExponent", Type = "float", Get = "comp.m_HeightShaping.HeightExponent", Set = "comp.m_HeightShaping.HeightExponent = {v}")
        OLO_PROPERTY(Name = "IslandFalloff", Type = "float", Get = "comp.m_HeightShaping.IslandFalloff", Set = "comp.m_HeightShaping.IslandFalloff = {v}")
        OLO_PROPERTY(Name = "IslandFalloffRadius", Type = "float", Get = "comp.m_HeightShaping.IslandFalloffRadius", Set = "comp.m_HeightShaping.IslandFalloffRadius = {v}")
        TerrainHeightShaping m_HeightShaping;

        // Automatic material assignment (serialized). When enabled (and a material
        // with layers + rules exist), the splatmap is generated from m_LayerRules
        // by height/slope each rebuild instead of being hand-painted.
        OLO_PROPERTY(Name = "AutoMaterial")
        bool m_AutoMaterial = false;
        TArray<TerrainLayerRule> m_LayerRules;
        OLO_PROPERTY(Name = "SplatmapGenResolution")
        u32 m_SplatmapGenResolution = 512;

        // LOD / tessellation settings (serialized)
        bool m_TessellationEnabled = true;
        f32 m_TargetTriangleSize = 8.0f; // Screen-space pixel target
        f32 m_MorphRegion = 0.3f;        // Morph blend fraction [0,1]

        // Streaming settings (serialized)
        bool m_StreamingEnabled = false;
        std::string m_TileDirectory; // Directory containing tile files
        std::string m_TileFilePattern = "tile_%d_%d.raw";
        f32 m_TileWorldSize = 256.0f;  // World-space size per tile
        u32 m_TileResolution = 513;    // Heightmap resolution per tile
        u32 m_StreamingLoadRadius = 3; // Tile load radius around camera
        u32 m_StreamingMaxTiles = 25;  // LRU tile budget

        // ── Adaptive virtual texturing (serialized, issue #715) ──
        //
        // An ALTERNATIVE surfacing path, not a replacement: with this off the
        // splat blend in Terrain_PBR / Terrain_GBuffer runs exactly as before.
        // With it on, that blend moves into a compute kernel that composites one
        // cache tile at a time and the fragment stage does a single indirection
        // lookup plus a cache sample, so shading cost stops scaling with layer
        // count and unique texel density stops being capped by the splatmap.
        //
        // Four of the five knobs below are a memory/density trade and nothing
        // else; the fifth (bakes per frame) is a rate. Defaults: 256 pages x 128
        // texels = 32768 virtual texels across the terrain (vs. a typical
        // 512-texel splatmap), held in a 16x16 tile cache of 2176^2 x RGBA8 x 2
        // layers = ~38 MB.
        OLO_PROPERTY(Name = "VirtualTextureEnabled")
        bool m_VirtualTextureEnabled = false;
        // Power of two. Also caps the mip chain: the indirection map halves this
        // per level and must reach 1x1, and the mip index has 4 bits.
        OLO_PROPERTY(Name = "VTVirtualPagesWide")
        OLO_SERIALIZE(Clamp, Min = 2, Max = 4096)
        u32 m_VTVirtualPagesWide = 256;
        // Power of two. Unique texels per page edge, excluding the border.
        OLO_PROPERTY(Name = "VTPageTexels")
        OLO_SERIALIZE(Clamp, Min = 8, Max = 1024)
        u32 m_VTPageTexels = 128;
        // Duplicated neighbourhood on each side of a cache tile — what lets the
        // cache be linearly filtered without bleeding across a page seam. At
        // least ONE: the cache is sampled with a linear filter, so a zero border
        // puts a neighbouring page's texels inside every edge tap.
        OLO_PROPERTY(Name = "VTBorderTexels")
        OLO_SERIALIZE(Clamp, Min = 1, Max = 32)
        u32 m_VTBorderTexels = 4;
        // Physical cache is this squared tiles. The residency budget.
        OLO_PROPERTY(Name = "VTCacheTilesWide")
        OLO_SERIALIZE(Clamp, Min = 2, Max = 256)
        u32 m_VTCacheTilesWide = 16;
        // Per-frame ceiling on tile composites — convergence speed traded
        // against frame-time stability.
        OLO_PROPERTY(Name = "VTMaxTileBakesPerFrame")
        OLO_SERIALIZE(Clamp, Min = 1, Max = 64)
        u32 m_VTMaxTileBakesPerFrame = 8;
        // ── Slices 3+4 (issue #715): adaptive images, compressed tiles ──
        //
        // With adaptivity on, VTVirtualPagesWide above becomes the virtual
        // ATLAS size and each of SectorsWide^2 terrain sectors owns a
        // variable-size image inside it, sized by what the feedback loop
        // reports the camera actually resolves — density follows the camera
        // instead of being uniform.
        OLO_PROPERTY(Name = "VTAdaptiveEnabled")
        bool m_VTAdaptiveEnabled = true;
        // Power of two. Capped at 8 (the sector table rides the terrain UBO
        // as a fixed 64-entry array), and further by the cache size: each
        // sector pins one tile.
        OLO_PROPERTY(Name = "VTSectorsWide")
        OLO_SERIALIZE(Clamp, Min = 1, Max = 8)
        u32 m_VTSectorsWide = 8;
        // Power of two. The finest image a sector can earn; the density
        // ceiling near the camera is this times VTPageTexels per sector.
        OLO_PROPERTY(Name = "VTMaxImagePagesWide")
        OLO_SERIALIZE(Clamp, Min = 1, Max = 4096)
        u32 m_VTMaxImagePagesWide = 64;
        // Blend two virtual mips per sample so a page-mip transition is a
        // cross-fade rather than a density step. Costs two extra cache taps.
        OLO_PROPERTY(Name = "VTTrilinearEnabled")
        bool m_VTTrilinearEnabled = true;
        // BC7 cache tiles, GPU-compressed at bake time: a quarter of the
        // VRAM of the RGBA8 cache for a small quality cost.
        OLO_PROPERTY(Name = "VTCompressedCache")
        bool m_VTCompressedCache = true;

        // Voxel override settings (serialized)
        bool m_VoxelEnabled = false;
        f32 m_VoxelSize = 1.0f;

        // Which mesher turns the voxel SDF into geometry (issue #727). The two
        // are not interchangeable quality settings: marching cubes produces a
        // smooth isosurface and is the right tool for caves and overhangs;
        // greedy cubic produces axis-aligned merged quads and is the right tool
        // for a blocky world. Selected per voxel volume, not globally.
        //
        // Reject, not Clamp: this is a discriminated mode, so saturating an
        // out-of-range value would silently pick the OTHER mesher rather than
        // fall back to the constructor default.
        OLO_PROPERTY(Name = "VoxelMesher", Type = "int", Get = "static_cast<int>(comp.m_VoxelMesher)", Set = "comp.m_VoxelMesher = static_cast<VoxelMesherKind>({v})")
        OLO_SERIALIZE(Reject, Min = 0, Max = 1)
        VoxelMesherKind m_VoxelMesher = VoxelMesherKind::MarchingCubes;

        // Runtime state — not serialized
        OLO_SERIALIZE(Skip)
        Ref<TerrainData> m_TerrainData;
        OLO_SERIALIZE(Skip)
        Ref<TerrainChunkManager> m_ChunkManager;
        OLO_SERIALIZE(Skip)
        Ref<TerrainMaterial> m_Material;
        OLO_SERIALIZE(Skip)
        Ref<TerrainStreamer> m_Streamer;
        // The voxel volume. Copies SHARE it, like m_Material, so an undo
        // snapshot, the inspector's snapshot and the voxel edit history keep
        // naming one volume; a copy that becomes a separate world takes its own
        // with DetachVoxelVolume (Scene::Copy, duplicate, prefab). Only AUTHORED
        // content (carved, painted, imported) is persisted, by SceneSerializer's
        // VoxelVolume block and the save game; an auto-seeded volume
        // (VoxelOverride::IsAutoSeeded) is a copy of the height field and is
        // re-seeded instead.
        OLO_SERIALIZE(Skip)
        Ref<VoxelOverride> m_VoxelOverride;
        // Owns the indirection map, the physical cache, the feedback ring and the
        // page cache. Created lazily on the first frame VT is enabled.
        OLO_SERIALIZE(Skip)
        Ref<TerrainVirtualTexture> m_VirtualTexture;
        OLO_SERIALIZE(Skip)
        std::unordered_map<VoxelCoord, VoxelMesh, VoxelCoordHash> m_VoxelMeshes;
        // Packed-quad greedy meshes + their in-flight task state (issue #727).
        // Only created when m_VoxelMesher == GreedyCubic.
        OLO_SERIALIZE(Skip)
        Ref<VoxelGreedyMeshBuilder> m_VoxelQuadMeshes;
        // Set when this component holds a volume but none of its meshes (a copy,
        // or an assignment that changed the volume). The next tick dirties every
        // chunk so the meshers rebuild it.
        OLO_SERIALIZE(Skip)
        bool m_VoxelRemeshAll = false;
        OLO_SERIALIZE(Skip)
        bool m_NeedsRebuild = true;
        OLO_SERIALIZE(Skip)
        bool m_MaterialNeedsRebuild = true;
        OLO_SERIALIZE(Skip)
        bool m_AutoSplatNeedsRebuild = true; // Regenerate the auto-material splatmap on next tick
        // The part of kept weights that was written for heights this terrain does
        // not have: the world they come from was edited there, or this one was
        // before its first build. The layer rules write only that part again once
        // the height field is built.
        OLO_SERIALIZE(Skip)
        std::optional<glm::uvec4> m_AutoSplatRefreshRegion;

        // Runtime token of the static Jolt height-field collision body (0 = none).
        // Set by Scene physics start, cleared on stop. NOT serialized, NOT copied.
        OLO_SERIALIZE(Skip)
        u64 m_RuntimeCollisionBodyToken = 0;

        TerrainComponent() = default;
        TerrainComponent(const TerrainComponent& other)
            : m_HeightmapPath(other.m_HeightmapPath), m_WorldSizeX(other.m_WorldSizeX), m_WorldSizeZ(other.m_WorldSizeZ), m_HeightScale(other.m_HeightScale), m_CollisionEnabled(other.m_CollisionEnabled), m_ProceduralEnabled(other.m_ProceduralEnabled), m_ProceduralSeed(other.m_ProceduralSeed), m_ProceduralResolution(other.m_ProceduralResolution), m_ProceduralOctaves(other.m_ProceduralOctaves), m_ProceduralFrequency(other.m_ProceduralFrequency), m_ProceduralLacunarity(other.m_ProceduralLacunarity), m_ProceduralPersistence(other.m_ProceduralPersistence), m_ProceduralErosionIterations(other.m_ProceduralErosionIterations), m_HeightShaping(other.m_HeightShaping), m_AutoMaterial(other.m_AutoMaterial), m_LayerRules(other.m_LayerRules), m_SplatmapGenResolution(other.m_SplatmapGenResolution), m_TessellationEnabled(other.m_TessellationEnabled), m_TargetTriangleSize(other.m_TargetTriangleSize), m_MorphRegion(other.m_MorphRegion), m_StreamingEnabled(other.m_StreamingEnabled), m_TileDirectory(other.m_TileDirectory), m_TileFilePattern(other.m_TileFilePattern), m_TileWorldSize(other.m_TileWorldSize), m_TileResolution(other.m_TileResolution), m_StreamingLoadRadius(other.m_StreamingLoadRadius), m_StreamingMaxTiles(other.m_StreamingMaxTiles), m_VirtualTextureEnabled(other.m_VirtualTextureEnabled), m_VTVirtualPagesWide(other.m_VTVirtualPagesWide), m_VTPageTexels(other.m_VTPageTexels), m_VTBorderTexels(other.m_VTBorderTexels), m_VTCacheTilesWide(other.m_VTCacheTilesWide), m_VTMaxTileBakesPerFrame(other.m_VTMaxTileBakesPerFrame), m_VTAdaptiveEnabled(other.m_VTAdaptiveEnabled), m_VTSectorsWide(other.m_VTSectorsWide), m_VTMaxImagePagesWide(other.m_VTMaxImagePagesWide), m_VTTrilinearEnabled(other.m_VTTrilinearEnabled), m_VTCompressedCache(other.m_VTCompressedCache), m_VoxelEnabled(other.m_VoxelEnabled), m_VoxelSize(other.m_VoxelSize), m_VoxelMesher(other.m_VoxelMesher), m_Material(other.m_Material), m_MaterialNeedsRebuild(other.m_MaterialNeedsRebuild)
        {
            // THE MATERIAL IS AUTHORED, not runtime state: its layers are what the
            // scene file's Layers block loads, and nothing rebuilds them. It is
            // shared like an asset (Regenerate keeps it for the same reason), with
            // its build state, so a built one is not rebuilt -- and so the Play
            // copy (Scene::Copy) and an undo assignment keep the turf they had.
            // Dropping it drew every textured terrain in Play with the untextured
            // fallback, and an undone terrain edit lost its material in edit mode.
            // The voxel volume is shared for the same reason (#1561).
            // The rest of the runtime state is not copied: it is rebuilt.
            m_VoxelOverride = other.m_VoxelOverride;
            m_VoxelRemeshAll = m_VoxelOverride != nullptr;
        }
        TerrainComponent& operator=(const TerrainComponent& other)
        {
            if (this != &other)
            {
                // Undoing a field the layer rules do not read keeps the paint over them.
                const bool keepPaint = m_Material && m_Material == other.m_Material && m_Material->IsHandPainted() &&
                                       !m_AutoSplatNeedsRebuild && GeneratesSameSplatmap(other);
                m_AutoSplatRefreshRegion = keepPaint ? RegionOfReplacedHeights() : std::nullopt;
                m_HeightmapPath = other.m_HeightmapPath;
                m_WorldSizeX = other.m_WorldSizeX;
                m_WorldSizeZ = other.m_WorldSizeZ;
                m_HeightScale = other.m_HeightScale;
                m_CollisionEnabled = other.m_CollisionEnabled;
                m_ProceduralEnabled = other.m_ProceduralEnabled;
                m_ProceduralSeed = other.m_ProceduralSeed;
                m_ProceduralResolution = other.m_ProceduralResolution;
                m_ProceduralOctaves = other.m_ProceduralOctaves;
                m_ProceduralFrequency = other.m_ProceduralFrequency;
                m_ProceduralLacunarity = other.m_ProceduralLacunarity;
                m_ProceduralPersistence = other.m_ProceduralPersistence;
                m_ProceduralErosionIterations = other.m_ProceduralErosionIterations;
                m_HeightShaping = other.m_HeightShaping;
                m_AutoMaterial = other.m_AutoMaterial;
                m_LayerRules = other.m_LayerRules;
                m_SplatmapGenResolution = other.m_SplatmapGenResolution;
                m_TessellationEnabled = other.m_TessellationEnabled;
                m_TargetTriangleSize = other.m_TargetTriangleSize;
                m_MorphRegion = other.m_MorphRegion;
                m_StreamingEnabled = other.m_StreamingEnabled;
                m_TileDirectory = other.m_TileDirectory;
                m_TileFilePattern = other.m_TileFilePattern;
                m_TileWorldSize = other.m_TileWorldSize;
                m_TileResolution = other.m_TileResolution;
                m_StreamingLoadRadius = other.m_StreamingLoadRadius;
                m_StreamingMaxTiles = other.m_StreamingMaxTiles;
                m_VirtualTextureEnabled = other.m_VirtualTextureEnabled;
                m_VTVirtualPagesWide = other.m_VTVirtualPagesWide;
                m_VTPageTexels = other.m_VTPageTexels;
                m_VTBorderTexels = other.m_VTBorderTexels;
                m_VTCacheTilesWide = other.m_VTCacheTilesWide;
                m_VTMaxTileBakesPerFrame = other.m_VTMaxTileBakesPerFrame;
                m_VTAdaptiveEnabled = other.m_VTAdaptiveEnabled;
                m_VTSectorsWide = other.m_VTSectorsWide;
                m_VTMaxImagePagesWide = other.m_VTMaxImagePagesWide;
                m_VTTrilinearEnabled = other.m_VTTrilinearEnabled;
                m_VTCompressedCache = other.m_VTCompressedCache;
                m_VoxelEnabled = other.m_VoxelEnabled;
                m_VoxelSize = other.m_VoxelSize;
                m_VoxelMesher = other.m_VoxelMesher;
                // The material and the voxel volume are shared, the material with
                // its build state (see the copy constructor); the runtime state is
                // reset and rebuilt.
                m_Material = other.m_Material;
                m_MaterialNeedsRebuild = other.m_MaterialNeedsRebuild;
                m_TerrainData = nullptr;
                m_ChunkManager = nullptr;
                m_Streamer = nullptr;
                // The same volume keeps its meshes: an inspector undo of an
                // unrelated field must not re-mesh a large authored volume.
                if (m_VoxelOverride != other.m_VoxelOverride)
                {
                    m_VoxelOverride = other.m_VoxelOverride;
                    m_VoxelMeshes.clear();
                    m_VoxelQuadMeshes = nullptr;
                    m_VoxelRemeshAll = m_VoxelOverride != nullptr;
                }
                m_VirtualTexture = nullptr;
                m_NeedsRebuild = true;
                m_AutoSplatNeedsRebuild = !keepPaint;
                m_RuntimeCollisionBodyToken = 0;
            }
            return *this;
        }
        TerrainComponent(TerrainComponent&&) noexcept = default;
        TerrainComponent& operator=(TerrainComponent&&) noexcept = default;

        // Script/runtime regeneration trigger. OLO_PROPERTY only generates field
        // get/set, so a script that changes Seed/Octaves/… has no bound way to
        // re-run generation. This is that trigger: drop the cached runtime data so
        // the next Scene::ProcessScene3DSharedLogic tick rebuilds the height field
        // from the current procedural params (instead of reusing the previously
        // generated TerrainData), and re-derives the dependent chunks + auto-splat.
        // Mirrors the copy-assignment "force rebuild" reset. The authored material
        // asset (m_Material) is deliberately kept — only the procedural height field
        // and what derives from it are regenerated. Bound to C# (Regenerate
        // internal-call) and Lua (usertype "regenerate") so gameplay scripts can
        // drive procedural worlds at runtime. Safe to call every frame; the actual
        // work happens once, on the next render tick.
        void Regenerate()
        {
            m_TerrainData = nullptr;  // force height-field regen from current params
            m_ChunkManager = nullptr; // force chunk/quadtree rebuild from new data
            m_Streamer = nullptr;     // streaming mode: re-init the streamer
            m_NeedsRebuild = true;
            m_AutoSplatNeedsRebuild = true; // re-derive auto-material splat from new heights
            // An AUTO-SEEDED cubic voxel volume is a dense copy of the OLD
            // height field, and in cubic mode the heightmap surface is hidden
            // (Scene.cpp), so leaving it here would keep rendering the
            // pre-regenerate terrain forever with no visible fallback - the
            // reseed condition only runs when the builder is absent. Dropping
            // both makes the next tick re-seed from the fresh height field.
            // A volume the USER carved is theirs and is never discarded.
            if (m_VoxelOverride && m_VoxelOverride->IsAutoSeeded())
            {
                m_VoxelOverride = nullptr;
                m_VoxelQuadMeshes = nullptr;
                m_VoxelMeshes.clear();
            }
        }

        // The volume a scene file or save game persists: the authored one, or
        // none for an auto-seeded copy of the height field, which re-seeds.
        [[nodiscard]] static Ref<VoxelOverride> AuthoredVoxelVolume(const TerrainComponent& terrain)
        {
            return terrain.m_VoxelOverride && !terrain.m_VoxelOverride->IsAutoSeeded() ? terrain.m_VoxelOverride
                                                                                       : nullptr;
        }

        // Stop sharing the volume with the component this was copied from.
        // Called where a copy becomes a separate world (Scene::Copy,
        // DuplicateEntity, prefab copies), so editing one cannot reach the
        // other: authored content is cloned, a seeded volume is dropped and
        // re-seeded from this terrain's own height field.
        void DetachVoxelVolume()
        {
            if (!m_VoxelOverride)
                return;
            if (m_VoxelOverride->IsAutoSeeded())
            {
                m_VoxelOverride = nullptr;
                m_VoxelMeshes.clear();
                m_VoxelQuadMeshes = nullptr;
            }
            else
            {
                m_VoxelOverride = m_VoxelOverride->Clone();
            }
            m_VoxelRemeshAll = false; // nothing shared is left to re-mesh
        }

        // Whether the layer rules generate the same splatmap for both terrains:
        // the height field, its extent, the rules and the resolution agree.
        [[nodiscard]] bool GeneratesSameSplatmap(const TerrainComponent& other) const
        {
            return m_AutoMaterial == other.m_AutoMaterial && m_LayerRules == other.m_LayerRules &&
                   m_SplatmapGenResolution == other.m_SplatmapGenResolution && m_HeightmapPath == other.m_HeightmapPath &&
                   Math::BitwiseEqual(m_WorldSizeX, other.m_WorldSizeX) && Math::BitwiseEqual(m_WorldSizeZ, other.m_WorldSizeZ) &&
                   Math::BitwiseEqual(m_HeightScale, other.m_HeightScale) && m_ProceduralEnabled == other.m_ProceduralEnabled &&
                   m_ProceduralSeed == other.m_ProceduralSeed && m_ProceduralResolution == other.m_ProceduralResolution &&
                   m_ProceduralOctaves == other.m_ProceduralOctaves &&
                   Math::BitwiseEqual(m_ProceduralFrequency, other.m_ProceduralFrequency) &&
                   Math::BitwiseEqual(m_ProceduralLacunarity, other.m_ProceduralLacunarity) &&
                   Math::BitwiseEqual(m_ProceduralPersistence, other.m_ProceduralPersistence) &&
                   m_ProceduralErosionIterations == other.m_ProceduralErosionIterations && m_HeightShaping == other.m_HeightShaping;
        }

        // Where the weights belong to heights that a terrain built from the same
        // source does not have.
        [[nodiscard]] std::optional<glm::uvec4> RegionOfReplacedHeights() const
        {
            return UniteHeightRegions(m_AutoSplatRefreshRegion, m_TerrainData ? m_TerrainData->GetReplacedRegion() : std::nullopt);
        }

        // Take the material of `source`, which is this terrain in another world:
        // the edit scene that Play copies, or the scene a save is loaded over.
        // The layers and their texture arrays are shared, like an asset. Where
        // the layer rules write the weights, this terrain gets splatmaps of its
        // own, so generating them cannot overwrite what the other world has
        // painted (#2193). Paint over the same ground comes along, and the first
        // height build then leaves it alone (see m_ChunkManager in
        // Scene::ProcessScene3DSharedLogic), except where `source` was graded,
        // sculpted or eroded: this terrain has the heights from before.
        void TakeMaterialOf(const TerrainComponent& source)
        {
            m_Material = source.m_Material;
            m_MaterialNeedsRebuild = source.m_MaterialNeedsRebuild;
            m_AutoSplatNeedsRebuild = true;
            m_AutoSplatRefreshRegion.reset();
            const bool rulesWriteWeights = m_AutoMaterial && !m_StreamingEnabled && !m_LayerRules.IsEmpty() &&
                                           m_Material && m_Material->GetLayerCount() > 0;
            if (!rulesWriteWeights)
                return;
            const bool wantsPaint = m_Material->IsHandPainted() && !source.m_AutoSplatNeedsRebuild && GeneratesSameSplatmap(source);
            const Ref<TerrainMaterial> painted = wantsPaint ? m_Material->CopyWithOwnSplatmaps(true) : nullptr;
            const bool keepPaint = painted != nullptr; // null also when the paint could not be read back
            m_Material = keepPaint ? painted : m_Material->CopyWithOwnSplatmaps(false);
            m_AutoSplatNeedsRebuild = !keepPaint;
            if (keepPaint)
                m_AutoSplatRefreshRegion = source.RegionOfReplacedHeights();
        }

        // Bound the scalars that size allocations, divide, or place the voxel
        // grid. Shared by the scene file and save-game readers, which both read
        // untrusted values; a non-finite value takes the default.
        void SanitizeScalars()
        {
            auto sanitize = [](f32& v, f32 lo, f32 hi, f32 fallback)
            { v = std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; };
            sanitize(m_WorldSizeX, 1.0e-3f, 1.0e6f, 256.0f);
            sanitize(m_WorldSizeZ, 1.0e-3f, 1.0e6f, 256.0f);
            sanitize(m_HeightScale, 0.0f, 1.0e6f, 64.0f);
            sanitize(m_ProceduralFrequency, 0.0f, 1.0e4f, 3.0f);
            sanitize(m_ProceduralLacunarity, 1.0e-3f, 64.0f, 2.0f);
            sanitize(m_ProceduralPersistence, 0.0f, 1.0f, 0.45f);
            sanitize(m_TargetTriangleSize, 1.0e-3f, 1.0e4f, 8.0f);
            sanitize(m_MorphRegion, 0.0f, 1.0f, 0.3f);
            sanitize(m_TileWorldSize, 1.0e-3f, 1.0e6f, 256.0f);
            sanitize(m_VoxelSize, 1.0e-3f, 1.0e6f, 1.0f);
        }

        // Compares the serialized fields plus WHICH voxel volume is held
        // (identity, not content: voxel edits have their own undo, and an
        // inspector snapshot shares the volume). Runtime state is rebuilt on
        // load so it is not considered for undo equality.
        auto operator==(const TerrainComponent& other) const -> bool
        {
            return m_HeightmapPath == other.m_HeightmapPath && Math::BitwiseEqual(m_WorldSizeX, other.m_WorldSizeX) && Math::BitwiseEqual(m_WorldSizeZ, other.m_WorldSizeZ) && Math::BitwiseEqual(m_HeightScale, other.m_HeightScale) && m_CollisionEnabled == other.m_CollisionEnabled && m_ProceduralEnabled == other.m_ProceduralEnabled && m_ProceduralSeed == other.m_ProceduralSeed && m_ProceduralResolution == other.m_ProceduralResolution && m_ProceduralOctaves == other.m_ProceduralOctaves && Math::BitwiseEqual(m_ProceduralFrequency, other.m_ProceduralFrequency) && Math::BitwiseEqual(m_ProceduralLacunarity, other.m_ProceduralLacunarity) && Math::BitwiseEqual(m_ProceduralPersistence, other.m_ProceduralPersistence) && m_ProceduralErosionIterations == other.m_ProceduralErosionIterations && m_HeightShaping == other.m_HeightShaping && m_AutoMaterial == other.m_AutoMaterial && m_LayerRules == other.m_LayerRules && m_SplatmapGenResolution == other.m_SplatmapGenResolution && m_TessellationEnabled == other.m_TessellationEnabled && Math::BitwiseEqual(m_TargetTriangleSize, other.m_TargetTriangleSize) && Math::BitwiseEqual(m_MorphRegion, other.m_MorphRegion) && m_StreamingEnabled == other.m_StreamingEnabled && m_TileDirectory == other.m_TileDirectory && m_TileFilePattern == other.m_TileFilePattern && Math::BitwiseEqual(m_TileWorldSize, other.m_TileWorldSize) && m_TileResolution == other.m_TileResolution && m_StreamingLoadRadius == other.m_StreamingLoadRadius && m_StreamingMaxTiles == other.m_StreamingMaxTiles && m_VirtualTextureEnabled == other.m_VirtualTextureEnabled && m_VTVirtualPagesWide == other.m_VTVirtualPagesWide && m_VTPageTexels == other.m_VTPageTexels && m_VTBorderTexels == other.m_VTBorderTexels && m_VTCacheTilesWide == other.m_VTCacheTilesWide && m_VTMaxTileBakesPerFrame == other.m_VTMaxTileBakesPerFrame && m_VTAdaptiveEnabled == other.m_VTAdaptiveEnabled && m_VTSectorsWide == other.m_VTSectorsWide && m_VTMaxImagePagesWide == other.m_VTMaxImagePagesWide && m_VTTrilinearEnabled == other.m_VTTrilinearEnabled && m_VTCompressedCache == other.m_VTCompressedCache && m_VoxelEnabled == other.m_VoxelEnabled && Math::BitwiseEqual(m_VoxelSize, other.m_VoxelSize) && m_VoxelMesher == other.m_VoxelMesher && m_VoxelOverride == other.m_VoxelOverride;
        }
    };

    struct FoliageComponent
    {
        // Serialized
        TArray<FoliageLayer> m_Layers;
        bool m_Enabled = true;

        // Runtime (not serialized)
        OLO_SERIALIZE(Skip)
        Ref<FoliageRenderer> m_Renderer;
        OLO_SERIALIZE(Skip)
        bool m_NeedsRebuild = true;

        // Defined in FoliageComponent.cpp, where FoliageRenderer is complete.
        FoliageComponent();
        ~FoliageComponent();
        FoliageComponent(const FoliageComponent& other);
        FoliageComponent& operator=(const FoliageComponent& other);
        FoliageComponent(FoliageComponent&&) noexcept;
        FoliageComponent& operator=(FoliageComponent&&) noexcept;

        // Compares serialized state only — runtime renderer is rebuild-on-load.
        auto operator==(const FoliageComponent& other) const -> bool
        {
            return m_Layers == other.m_Layers && m_Enabled == other.m_Enabled;
        }
    };

    // ── Foliage interaction source (issue #1238) ─────────────────────────
    //
    // Put this on anything that should push foliage aside — a character, an
    // animal, a rolling boulder. Its ENTITY TRANSFORM is the influence's
    // position, so nothing else has to be kept in sync and a source parented to
    // a bone works without a line of code; Scene's shared 3D path collects one
    // influence per enabled component each frame and hands the set to
    // FoliageInteractionField.
    //
    // THIS COMPONENT IS THE FEATURE'S SWITCH. A scene with none of them
    // publishes an empty influence set, and the foliage shaders then contribute
    // exactly 0.0 — so adding the component is what turns bending on, and no
    // existing scene changes because someone shipped this code. Per-species
    // sensitivity lives on the other side, in FoliageLayer::InteractionResponse.
    struct FoliageInteractionComponent
    {
        // World-space radius of the influence cylinder. The bend falls off to
        // nothing at exactly this distance, so it is also the culling bound
        // every plant outside it is spared by.
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 64.0f)
        f32 m_Radius = 1.0f;
        // How far ABOVE the entity a plant's root may sit and still bend. A
        // cylinder, not a sphere: a character's origin is at its feet and grass
        // roots are on the ground, so a sphere would either miss the grass
        // underfoot or reach up onto the terrace above.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 64.0f)
        f32 m_Height = 1.5f;
        // Peak displacement in world units, at the centre, at full response.
        // The ceiling mirrors kFoliageInteractionMaxStrength, which is what the
        // instance bounds are padded by — raising one without the other would
        // let a plant bend out of the box that decides whether it is drawn.
        // A bigger bend is asked for on the LAYER, via InteractionResponse,
        // because that is what also widens the bound.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_Strength = 1.0f;
        // Radial falloff exponent. 1 is linear, higher concentrates the bend
        // under the actor instead of spreading it over the whole radius.
        OLO_SERIALIZE(Clamp, Min = 0.25f, Max = 16.0f)
        f32 m_Falloff = 2.0f;
        // SECONDS for the bend to relax once the actor has gone — a time
        // constant, never a per-frame rate. See FoliageSpringStep: this is what
        // makes the recovery identical at 30 and at 144 fps.
        OLO_SERIALIZE(Clamp, Min = 0.02f, Max = 8.0f)
        f32 m_RecoverySeconds = 0.6f;
        // How far the actor travels before it plants a new influence and leaves
        // the old one behind to recover on its own. 0 means no trail: the
        // influence simply follows the actor and the grass springs up the
        // instant it passes. Roughly a stride length is what reads as
        // footprints.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 64.0f)
        f32 m_TrailSpacing = 0.0f;
        bool m_Enabled = true;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp,
        // so no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;

        FoliageInteractionComponent() = default;
        FoliageInteractionComponent(const FoliageInteractionComponent&) = default;
        FoliageInteractionComponent& operator=(const FoliageInteractionComponent&) = default;
        FoliageInteractionComponent(FoliageInteractionComponent&&) noexcept = default;
        FoliageInteractionComponent& operator=(FoliageInteractionComponent&&) noexcept = default;

        auto operator==(const FoliageInteractionComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(FoliageInteractionComponent) == 28,
                  "FoliageInteractionComponent must have no padding: see BitwiseEqualLayoutTest");

    // ── Water Surface ────────────────────────────────────────────────────

    struct WaterComponent
    {
        // Serialized
        f32 m_WorldSizeX = 100.0f;
        f32 m_WorldSizeZ = 100.0f;
        f32 m_WaveAmplitude = 0.5f;
        f32 m_WaveFrequency = 1.0f;
        f32 m_WaveSpeed = 1.0f;
        glm::vec2 m_WaveDir0 = { 1.0f, 0.0f };
        f32 m_WaveSteepness0 = 0.5f;
        f32 m_Wavelength0 = 10.0f;
        glm::vec2 m_WaveDir1 = { 0.7f, 0.7f };
        f32 m_WaveSteepness1 = 0.3f;
        f32 m_Wavelength1 = 15.0f;
        glm::vec3 m_WaterColor = { 0.1f, 0.4f, 0.5f };
        glm::vec3 m_DeepColor = { 0.0f, 0.1f, 0.2f };
        f32 m_Transparency = 0.6f;
        // Schlick FRESNEL F0, not an artistic "how shiny" slider — Water.glsl
        // evaluates `F0 + (1 - F0) * pow(1 - NdotV, FresnelPower)` with this as
        // F0, so it is the reflectance looking straight DOWN at the surface.
        // Water's real value is ~0.02: near-transparent from above (you see the
        // body colour and what is under it) and a mirror only at grazing angles,
        // which Fresnel produces on its own. Raising it does not make the water
        // "more reflective" so much as make it reflective at angles where real
        // water is not — at 0.5 the surface was half mirror even from directly
        // overhead, which also hands the reflection term the whole frame to
        // alias in (#943). Range stays [0, 1] for a deliberately unphysical look.
        f32 m_Reflectivity = 0.02f;
        f32 m_FresnelPower = 5.0f;
        f32 m_SpecularIntensity = 1.0f;
        u32 m_GridResolutionX = 128;
        u32 m_GridResolutionZ = 128;
        bool m_Enabled = true;

        // Normal map scrolling
        glm::vec2 m_NormalMapScrollDir0 = { 1.0f, 0.0f };
        glm::vec2 m_NormalMapScrollDir1 = { 0.0f, 1.0f };
        f32 m_NormalMapScrollSpeed0 = 0.02f;
        f32 m_NormalMapScrollSpeed1 = 0.015f;
        f32 m_NormalMapTiling = 1.0f;
        f32 m_NoiseIntensity = 0.3f;

        // Normal map asset handles (serialized)
        AssetHandle m_NormalMap0 = 0;
        AssetHandle m_NormalMap1 = 0;
        AssetHandle m_NoiseTexture = 0;

        // Depth-based effects
        bool m_RefractionEnabled = true;
        f32 m_DepthSofteningDistance = 2.0f;
        f32 m_RefractionDistortion = 0.05f;
        f32 m_RefractionHeightFactor = 0.5f;
        glm::vec3 m_RefractionColor = { 0.0f, 0.05f, 0.1f };

        // Foam
        AssetHandle m_FoamTexture = 0;
        f32 m_FoamHeightStart = 0.3f;
        f32 m_FoamFadeDistance = 0.5f;
        f32 m_FoamTiling = 2.0f;
        f32 m_FoamBrightness = 1.5f;
        f32 m_FoamAngleExponent = 2.0f;
        f32 m_ShorelineFoamPower = 3.0f;
        // Fraction of the surface whitecaps are allowed to appear on, before the
        // height/angle terms narrow it further (issue #943). Foam is gated by a
        // world-space noise field so crests do not ALL break at once; that gate
        // used to be hardcoded at "roughly the top 10% of the noise", which left
        // a storm with about 1% actual foam coverage once the height, distance
        // and pattern terms had each multiplied it down — far too little for a
        // built sea to read as rougher than a calm one.
        //
        // 0 = no whitecaps at all; the 0.12 default reproduces exactly the old
        // hardcoded gate, so an existing scene looks unchanged. Raise it for a
        // storm. It is the fraction of the NOISE range that opens the gate, not
        // a literal screen coverage, because the terms downstream still apply.
        f32 m_FoamCoverage = 0.12f;

        // --- Boat / actor wake foam (issue #967) ---
        // A world-anchored, toroidally stored disturbance field, written by a
        // compute pass from generic radius/strength splats and sampled on TOP
        // of the procedural / shoreline / Jacobian foam above. Boats are one
        // client; propellers, impacts and scripts submit through the same API.
        //
        // These are SCENE-level controls even though they live on the component
        // — there is one field per frame, and the dominant enabled
        // WaterComponent publishes it (the same "largest surface wins" rule the
        // planar reflection uses). A second water tile does not get a second
        // field.
        //
        // NOTE these are NOT free to add. WaterComponent holds Ref<> runtime
        // state, so it is excluded from the generated serializer blocks AND it
        // hand-writes its copy constructor and operator== — which makes those
        // two per-FIELD lists. A field added here and nowhere else round-trips
        // through scene YAML perfectly and still: reverts to its default the
        // moment you press Play (missing from CopySerializedStateFrom below),
        // or records no undo entry (missing from operator==). See CLAUDE.md,
        // "Definition of done" §3, and m_FoamCoverage (#943) as the worked
        // example of every touch-point one of these needs.
        bool m_WakeFoamEnabled = false;
        // Multiplier on the sampled field. 0 disables the sampling too, so
        // turning it off can never leave a stale field on screen.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_WakeFoamIntensity = 1.0f;
        // Seconds for a disturbance to halve. Drives an exponential decay, so
        // the wake fades at the same wall-clock rate regardless of frame rate.
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 120.0f)
        f32 m_WakeFoamHalfLife = 6.0f;
        // Camera distances over which the wake fades out. Deliberately much
        // longer than the crest-foam fade: that one exists because procedural
        // whitecaps alias into a white wash near the horizon (#943), which a
        // low-frequency world-anchored trail does not do — and fading a wake at
        // 45 m would delete it behind any chase camera.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 2000.0f)
        f32 m_WakeFoamFadeStart = 60.0f;
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 4000.0f)
        f32 m_WakeFoamFadeEnd = 220.0f;

        // Subsurface scattering approximation
        glm::vec3 m_SSSColor = { 0.0f, 0.5f, 0.4f };
        f32 m_SSSIntensity = 0.5f;

        // Screen Space Reflections
        bool m_SSREnabled = true;
        f32 m_SSRMaxSteps = 64.0f;
        f32 m_SSRStepSize = 0.1f;
        f32 m_SSRMaxDistance = 50.0f;
        f32 m_SSRThickness = 0.5f;

        // Planar (mirror) reflections — a true second render of the
        // opaque scene from a camera mirrored across this surface, produced by
        // PlanarReflectionRenderPass and sampled projectively in the shader.
        // Forward / forward+ path only; one reflective surface drives the single
        // global reflection plane per frame. Intensity scales the contribution;
        // distortion perturbs the projected UV by the surface normal for ripples.
        bool m_PlanarReflectionsEnabled = false;
        f32 m_PlanarReflectionIntensity = 1.0f;
        f32 m_PlanarReflectionDistortion = 0.02f;

        // Tessellation
        f32 m_TessellationFactor = 8.0f;
        bool m_TessellationEnabled = false;
        f32 m_TessMinDistance = 10.0f;
        f32 m_TessMaxDistance = 200.0f;

        // Projected grid (issue #1035, water-ocean.md §4.1). Reads the surface
        // mesh's (u, v) as a SCREEN coordinate and ray-casts it onto the water
        // plane, so m_GridResolutionX/Z stops meaning "quads across the world"
        // and starts meaning "quads across the viewport" — vertex count is then
        // set by screen resolution instead of by m_WorldSizeX/Z.
        //
        // Off by default, deliberately: it changes where every water vertex
        // lands, so a scene opts in and its goldens move with it in the same
        // commit. The measurement that chose it over gradient-adaptive
        // tessellation is WaterGeometryLodProfileTest; the contract is
        // Renderer/Water/WaterSurfaceLod.h; water-ocean.md §4.1 records the
        // five things that are load-bearing, four of which only a captured
        // frame could find.
        //
        // A scene that turns this on wants a much LOWER m_GridResolutionX/Z than
        // the world-space grid needed, but not as low as the viewport suggests:
        // part of the grid is laid out deliberately OUTSIDE the frame so a wave
        // crest can lift water into the bottom edge, and at a 3 m eye that skirt
        // is ~60% of the rows. 256x144 measures ~60 px under every on-screen
        // triangle at a grazing angle, where the same surface as a 512x512 world
        // grid was drawing 80% of its triangles sub-pixel.
        bool m_ProjectedGridEnabled = false;

        // Underwater rendering (water-ocean.md §7.2)
        // Applied as a screen-space exponential color shift when the camera
        // sits below the water plane. Density is a per-metre absorption
        // coefficient; the depth-fade math mirrors UnderwaterFog::Apply()
        // (UnderwaterFog.h) and is pinned by UnderwaterFogMathTest.
        glm::vec3 m_UnderwaterFogColor = { 0.05f, 0.15f, 0.25f };
        f32 m_UnderwaterFogDensity = 0.08f;

        // Submerged refraction distortion (§7.2, bullet 2) — a screen-space wobble
        // + chromatic split applied to the underwater image by the tone-map pass
        // when the camera is below the surface. Strength is in UV units (0 = off);
        // mirrored by UnderwaterCaustics::RefractionOffset (UnderwaterCaustics.h).
        f32 m_UnderwaterRefractionStrength = 0.006f; // UV-space wobble amplitude (0 disables)
        f32 m_UnderwaterRefractionScale = 18.0f;     // spatial frequency of the wobble
        f32 m_UnderwaterRefractionSpeed = 1.2f;      // wobble scroll speed
        f32 m_UnderwaterChromaticStrength = 0.4f;    // per-channel UV split (fraction of the wobble)

        // Caustics (§7.1) — animated light pattern projected onto submerged
        // geometry by the tone-map pass, faded by depth below the surface and by
        // upward-facing-ness / sun overhead-ness. Intensity 0 disables. Pattern +
        // depth-fade mirrored by UnderwaterCaustics (UnderwaterCaustics.h).
        f32 m_CausticsIntensity = 0.5f;                    // additive caustic brightness (0 disables)
        f32 m_CausticsScale = 0.35f;                       // world-space frequency of the caustic cells
        f32 m_CausticsSpeed = 0.6f;                        // caustic animation speed
        f32 m_CausticsMaxDepth = 25.0f;                    // metres below surface where caustics fade to zero
        glm::vec3 m_CausticsColor = { 0.7f, 0.85f, 1.0f }; // caustic light tint (slightly blue-white)

        // Volumetric light shafts / "god rays" (§3.3) — a screen-space radial
        // blur that marches from each pixel toward the sun's screen position,
        // accumulating where the path through the water toward the sun is
        // unoccluded (depth-based, so solid geometry casts the dark gaps between
        // shafts). Added on top of the submerged image by the tone-map pass so
        // shafts of sunlight stream down through the water, dappled by the surface
        // waves (sharing the caustic scale/speed). Only visible when the camera is
        // below the surface and the sun is above the horizon AND on screen (in front
        // of the camera). Intensity 0 disables. The decay normaliser mirrors
        // UnderwaterCaustics::GodRayDecaySum and the dapple UnderwaterCaustics::GodRayDapple.
        f32 m_GodRayIntensity = 0.5f;                    // master brightness of the shafts (0 disables)
        f32 m_GodRayDecay = 0.97f;                       // march weighting falloff toward the sun (<1)
        f32 m_GodRayDensity = 0.85f;                     // march length toward the sun (fraction of screen distance)
        f32 m_GodRayWeight = 1.0f;                       // shaft strength — peak in-scatter at full openness (x intensity)
        glm::vec3 m_GodRayColor = { 1.0f, 0.95f, 0.8f }; // warm sun tint of the shafts
        u32 m_GodRaySamples = 48;                        // radial-blur step count (quality/perf trade-off)
        f32 m_GodRayDappleFloor = 0.35f;                 // surface-wave shimmer trough darkness (0 = full extinction, 1 = no dapple)
        f32 m_GodRaySunFalloff = 16.0f;                  // sun-source tightness (higher = narrower shafts)

        bool m_RenderFromBelow = true; // Allow the water plane to be visible from below

        // FFT ocean (water-ocean.md §1 — Tessendorf spectral ocean).
        // When enabled, the surface samples a GPU displacement/normal field derived
        // from an ocean spectrum (OceanFFTField) instead of summing Gerstner waves.
        // The Gerstner path stays available (toggle off) for comparison/fallback.
        bool m_UseFFT = false;
        u32 m_FFTResolution = 128;                     ///< FFT grid size N (power of two); CPU cost ~ N² log N
        f32 m_FFTPatchSize = 80.0f;                    ///< L, world tile size in metres (the field repeats every L)
        f32 m_FFTWindSpeed = 18.0f;                    ///< V, wind speed (m/s) — sets the dominant wavelength
        glm::vec2 m_FFTWindDirection = { 1.0f, 0.0f }; ///< wind heading (normalised on use)
        f32 m_FFTAmplitude = 2.0f;                     ///< Phillips spectrum energy scale
        f32 m_FFTChoppiness = 1.2f;                    ///< horizontal-displacement (sharp crests) scale
        f32 m_FFTHeightScale = 1.0f;                   ///< artistic multiplier on the vertical displacement
        u32 m_FFTSeed = 1337;                          ///< RNG seed for the spectrum (deterministic look)
        bool m_FFTUseGpuCompute = true;                ///< generate the field with the compute butterfly FFT (§1.2); off = CPU reference path

        // Band-limited multi-cascade preset (§1.3, issue #969). THREE, the
        // default since #1502, selects the fixed three-band preset, which
        // treats m_FFTPatchSize as the MID band and derives a broad and a fine
        // tile either side of it at non-commensurate ratios, one of them
        // rotated — long swell for the horizon, close chop for the bow, and no
        // lattice the eye can lock onto. ONE is a single tile at
        // m_FFTPatchSize carrying the whole spectrum, which is also the tile
        // size at which the sea visibly repeats; a scene authors it when it
        // wants that look. Everything else
        // about it (tile ratios, band limits, per-band resolutions, the
        // rotation) is fixed in Renderer/Ocean/OceanCascades.h and deliberately
        // NOT authored per scene: the issue's non-goal is a knob surface before
        // the preset is visually proven.
        //
        // Values other than 1 and 3 are rejected to the default on load.
        u32 m_FFTCascades = Ocean::kDefaultOceanCascadeCount;

        // Spectrum selection (water-ocean.md §1.4). Phillips is the
        // classic Tessendorf spectrum; JONSWAP gives a sharper fetch-limited peak
        // (Atlantic/Pacific swell). Defaults to Phillips so existing scenes look
        // unchanged. Gamma/fetch only affect the JONSWAP path.
        Ocean::SpectrumType m_FFTSpectrumType = Ocean::SpectrumType::Phillips;
        f32 m_FFTJonswapGamma = 3.3f;      ///< γ peak-enhancement (JONSWAP only); 1 ≈ Pierson-Moskowitz
        f32 m_FFTJonswapFetch = 100000.0f; ///< fetch in metres the wind blows over (JONSWAP only) — sets the peak frequency

        // --- Boat / actor wake SHAPE (issue #968) ---------------------------
        //
        // #967's fields above give the wake its FOAM; these give it the water's
        // SHAPE — a bow bump, a stern trough, a Kelvin V-ridge from historical
        // hull poses, and a suppression of the ocean displacement inside the
        // hull footprint so a crest cannot rise through the deck. Published to
        // WaterWakeSystem by the same "largest surface wins" rule the foam field
        // and the planar reflection use.
        //
        // Same warning as the #967 block above, and it applies field-for-field:
        // WaterComponent hand-writes its copy and its operator==, so each of
        // these needs an entry in BOTH or it round-trips through YAML perfectly
        // and still reverts on Play, or records no undo.
        bool m_WakeShapeEnabled = false;

        // THE VISUAL-ONLY SWITCH.
        //
        // Off — the default — means the wake shapes what you SEE and nothing
        // that floats. That is the right default for a scene whose CPU/GPU
        // parity has not been established, because the two failure modes differ
        // in kind: a visual wake that is wrong looks wrong, whereas a physical
        // wake that is wrong launches the boat, and that is a gameplay
        // regression rather than a rendering one. Turn it on once the scene
        // looks right.
        bool m_WakeShapeAffectsPhysics = false;

        // Multiplier on the wake height. 0 disables the height AND the hull
        // suppression, so turning it off cannot leave a footprint pressed into
        // the sea.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_WakeShapeHeightScale = 1.0f;
        // How much of the ocean displacement the hull footprint removes. 1 is
        // dead flat inside the hull; the default leaves a little life in the
        // water against the topsides rather than a visible rectangle of calm.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_WakeShapeFlattenStrength = 0.9f;

        // --- Shore wave deformation (issue #1033) ---------------------------
        // Waves shoal, refract and break against a seabed depth field resampled
        // from the scene's terrain. The contract, and every relation these
        // drive, are in Renderer/Water/WaterShoreDepth.h.
        //
        // OFF by default, and for the same reason the wake fields are: a water
        // tile with no terrain under it gets a field that is deep everywhere,
        // which costs a 512x512 bake and one vertex fetch to change nothing.
        // A scene that has islands opts in.
        bool m_ShoreWavesEnabled = false;

        // The a/h limit the surf zone breaks at. 0.39 is the physical value
        // (WaterShore::kBreakerIndex — a solitary wave breaks at H ~ 0.78 h, and
        // Gerstner amplitude is half the height). LOWERING it moves the breaker
        // line into deeper water and widens the visible band, which is an art
        // decision on a sea whose amplitude is small for Nyquist reasons rather
        // than for physical ones — see the WaveAmplitude note in Drift.olo.
        OLO_SERIALIZE(Clamp, Min = 0.02f, Max = 2.0f)
        f32 m_ShoreBreakerIndex = 0.39f;
        // Multiplier on the breaking-wave foam. 0 keeps the geometry and drops
        // the white water, which is the useful setting for A/B-ing whether a
        // shoreline reads because of the shape or only because of the foam.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_ShoreFoamGain = 1.0f;
        // Camera distances over which the breaker foam fades. Deliberately far
        // longer than the crest-foam fade — surf on a beach is exactly the
        // signal you are meant to see from a boat well offshore, whereas that
        // fade exists for a horizon-aliasing failure mode (#943) a shoreline
        // band does not have.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 5000.0f)
        f32 m_ShoreFoamFadeStart = 120.0f;
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 5000.0f)
        f32 m_ShoreFoamFadeEnd = 400.0f;

        // --- Advected open-ocean foam (issue #1034, §2.2) --------------------
        // Whitecaps are a static function of the surface today: the shader
        // whitens wherever the FFT is folding right now, so they appear and
        // vanish IN PLACE. Real foam is laid down where the wave broke and then
        // drifts with the surface. Turning this on stores a foam density field
        // and advects it; the contract is Renderer/Water/WaterFoam.h.
        //
        // REQUIRES m_UseFFT. The deposit criterion is the FFT's own folding
        // Jacobian, so a Gerstner sea has nothing to deposit from — the system
        // reports the feature off in that case rather than running an empty
        // pass. OFF by default, like every other water addition, so no existing
        // scene changes what it renders.
        bool m_FoamAdvectionEnabled = false;
        // Shader multiplier on the advected field. 0 keeps the pass running and
        // makes the result invisible — the A/B setting for telling advected
        // foam apart from the crest and shoreline terms it sits alongside.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_FoamAdvectionIntensity = 1.0f;
        // Seconds for deposited foam to halve. Shorter than the wake's on
        // purpose: a whitecap is gone in a few seconds, a boat's churn is not.
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 120.0f)
        f32 m_FoamAdvectionHalfLife = 3.5f;
        // Fold signal (saturate(1 - Jacobian)) at which foam starts being laid
        // down. RAISE it for a calm sea that should only foam in the steepest
        // crests; lower it for a storm that should be white all over.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 0.99f)
        f32 m_FoamAdvectionThreshold = 0.10f;
        // Fraction of the FFT wind speed taken as the mean surface drift. This
        // is the ONLY part of the advecting velocity with a non-zero mean, so
        // it is the whole reason a foam patch ends up somewhere else instead of
        // oscillating about where it started. The physical Stokes-drift figure
        // is nearer 1.5%; the default exaggerates it so the drift is visible
        // over a handful of frames.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 0.5f)
        f32 m_FoamAdvectionDrift = 0.03f;

        // --- Bubble / spray particles (issue #1034, §2.3) --------------------
        // GPU particles thrown off crests that fold hard enough, with ballistic
        // motion and wind drag. Shares its crest criterion with foam advection
        // above — literally the same function, so a crest that sprays is a
        // crest that foams — and, like it, REQUIRES m_UseFFT.
        //
        // OFF by default. Emission is CPU-side (the criterion reads the ocean's
        // retained CPU proxy, so it costs no GPU readback) and is skipped
        // entirely when the sea is not folding, which is the §2.3 acceptance
        // criterion "does not emit on a calm sea".
        bool m_SprayEnabled = false;
        // Fold signal a crest must exceed to spray. Clamped UP to the foam
        // deposit threshold at publish time, never below it: spray is the
        // louder half of the same phenomenon, and droplets flying off water
        // that never went white read as a foam bug.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 0.99f)
        f32 m_SprayThreshold = 0.22f;
        // Particles per second from one sample cell at full fold. A PER-CELL
        // rate, so widening the radius adds spray rather than thinning what is
        // already there.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 200.0f)
        f32 m_SprayRate = 6.0f;
        // How far from the camera crests are sampled, metres. Each cell is one
        // CPU cascade sample, and the emitter strides rather than truncating
        // past its own cap, so raising this thins the sampling instead of
        // cutting the far half off.
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 400.0f)
        f32 m_SprayRadius = 38.0f;
        // Initial upward speed of a droplet, m/s.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 30.0f)
        f32 m_SprayLaunchSpeed = 2.6f;
        // Seconds a droplet lives. Sized to the ballistic arc it actually
        // flies — at the default launch speed it is back at the surface in
        // about 0.6 s.
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 20.0f)
        f32 m_SprayLifetime = 0.9f;
        // Billboard size, metres. A PUFF standing for a cluster of droplets,
        // not a single droplet — a real droplet is millimetres across and
        // subtends under a pixel at any distance you would see spray from.
        OLO_SERIALIZE(Clamp, Min = 0.005f, Max = 2.0f)
        f32 m_SprayParticleSize = 0.25f;

        // --- Rain-impact ripples (issue #1034, §7.3) -------------------------
        // Small expanding rings stippling the surface while precipitation is
        // active. Procedural and normal-only; the contract is
        // Renderer/Water/WaterRainRipples.h.
        //
        // This flag is only half the gate: the OTHER half is whether it is
        // actually raining, which the water tile cannot know. Both have to be
        // true, and WaterRainRippleSystem is where they meet. So leaving this
        // on in a scene with no weather costs nothing — the shader's
        // `u_RainRippleParams.x <= 0` early-out fires on the precipitation half
        // alone.
        //
        // OFF by default, like the wake and shore flags, so no existing scene
        // changes what it renders.
        bool m_RainRipplesEnabled = false;
        // Artist gain on the ripple slope, multiplied by the live precipitation
        // intensity. 0 keeps the feature wired up and makes it invisible, which
        // is the useful setting for A/B-ing whether a wet-looking sea is the
        // ripples or the rest of the weather.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_RainRippleStrength = 1.0f;
        // Camera distances over which the ripples fade out. MUCH shorter than
        // any other water fade, and not an art choice: the ripple cell grid is
        // 0.55 m, so the field is undersampled within a few tens of metres and
        // has to be dropped rather than filtered
        // (docs/agent-rules/water-shading-nyquist.md §3).
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 2000.0f)
        f32 m_RainRippleFadeStart = 18.0f;
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 4000.0f)
        f32 m_RainRippleFadeEnd = 45.0f;

        // Runtime (not serialized)
        OLO_SERIALIZE(Skip)
        Ref<Mesh> m_WaterMesh;
        OLO_SERIALIZE(Skip)
        Ref<Ocean::OceanFFTField> m_OceanField; ///< lazily-created FFT cascade (runtime)
        OLO_SERIALIZE(Skip)
        bool m_NeedsRebuild = true;

        // Pack wave direction + steepness + wavelength into a vec4 for shader UBO.
        [[nodiscard]] glm::vec4 PackWaveDir0() const
        {
            return { m_WaveDir0.x, m_WaveDir0.y, m_WaveSteepness0, m_Wavelength0 };
        }
        [[nodiscard]] glm::vec4 PackWaveDir1() const
        {
            return { m_WaveDir1.x, m_WaveDir1.y, m_WaveSteepness1, m_Wavelength1 };
        }

        WaterComponent() = default;

        // Bitwise comparison for undo/redo change detection (SonarQube rule 2a: no float ==).
        // memcmp on contiguous float/vec blocks; regular == for non-float fields.
        // Runtime fields (m_WaterMesh, m_NeedsRebuild) intentionally excluded.
        auto operator==(WaterComponent const& o) const -> bool
        {
            // Helper: memcmp a contiguous range [&first .. &last+sizeof(last)) in *this vs o
            auto blkEq = [this, &o](auto const& selfFirst, auto const& selfLast) -> bool
            {
                auto const* a = reinterpret_cast<unsigned char const*>(&selfFirst);
                auto const len = reinterpret_cast<unsigned char const*>(&selfLast) + sizeof(selfLast) - a;
                auto const off = a - reinterpret_cast<unsigned char const*>(this);
                return std::memcmp(a, reinterpret_cast<unsigned char const*>(&o) + off,
                                   static_cast<sizet>(len)) == 0;
            };
            // clang-format off
            return blkEq(m_WorldSizeX, m_Wavelength1)           // f32*5 + vec2 + f32*2 + vec2 + f32*2
                && blkEq(m_WaterColor, m_SpecularIntensity)     // vec3*2 + f32*4
                && m_GridResolutionX == o.m_GridResolutionX
                && m_GridResolutionZ == o.m_GridResolutionZ
                && m_Enabled == o.m_Enabled
                && blkEq(m_NormalMapScrollDir0, m_NoiseIntensity) // vec2*2 + f32*4
                && m_NormalMap0 == o.m_NormalMap0
                && m_NormalMap1 == o.m_NormalMap1
                && m_NoiseTexture == o.m_NoiseTexture
                && m_RefractionEnabled == o.m_RefractionEnabled
                && blkEq(m_DepthSofteningDistance, m_RefractionColor) // f32*3 + vec3
                && m_FoamTexture == o.m_FoamTexture
                // Wake foam (issue #967) SPLIT this run in three, and the split
                // is load-bearing rather than cosmetic. `blkEq` memcmps a
                // contiguous range of members, which is only valid while that
                // range contains no PADDING — padding bytes are indeterminate,
                // so a memcmp across them can report two identical components as
                // different. Inserting `bool m_WakeFoamEnabled` between
                // m_FoamCoverage and m_WakeFoamIntensity introduces exactly that:
                // one bool followed by three pad bytes. It is compared on its
                // own, which is why every other bool in this operator is too.
                && blkEq(m_FoamHeightStart, m_FoamCoverage)    // f32*7
                && m_WakeFoamEnabled == o.m_WakeFoamEnabled
                && blkEq(m_WakeFoamIntensity, m_SSSIntensity)  // f32*4 + vec3 + f32
                && m_SSREnabled == o.m_SSREnabled
                && blkEq(m_SSRMaxSteps, m_SSRThickness)        // f32*4
                && m_PlanarReflectionsEnabled == o.m_PlanarReflectionsEnabled
                && blkEq(m_PlanarReflectionIntensity, m_PlanarReflectionDistortion) // f32*2
                && blkEq(m_TessellationFactor, m_TessellationFactor) // f32
                && m_TessellationEnabled == o.m_TessellationEnabled
                && blkEq(m_TessMinDistance, m_TessMaxDistance) // f32*2
                && m_ProjectedGridEnabled == o.m_ProjectedGridEnabled
                && blkEq(m_UnderwaterFogColor, m_GodRayColor) // vec3 + f32 + f32*8 + vec3 + f32*4 + vec3
                && m_GodRaySamples == o.m_GodRaySamples
                && blkEq(m_GodRayDappleFloor, m_GodRaySunFalloff) // f32*2
                && m_RenderFromBelow == o.m_RenderFromBelow
                && m_UseFFT == o.m_UseFFT
                && m_FFTResolution == o.m_FFTResolution
                && blkEq(m_FFTPatchSize, m_FFTWindSpeed)       // f32*2
                && blkEq(m_FFTWindDirection, m_FFTHeightScale) // vec2 + f32*3
                && m_FFTSeed == o.m_FFTSeed
                && m_FFTUseGpuCompute == o.m_FFTUseGpuCompute
                && m_FFTCascades == o.m_FFTCascades
                && m_FFTSpectrumType == o.m_FFTSpectrumType
                && blkEq(m_FFTJonswapGamma, m_FFTJonswapFetch) // f32*2
                // Wake shape (issue #968). Two bools compared individually and
                // the two floats as one block, for the padding reason the #967
                // note above spells out: `bool bool` is followed by two pad
                // bytes before the first f32, and a memcmp spanning them can
                // report two identical components as different.
                && m_WakeShapeEnabled == o.m_WakeShapeEnabled
                && m_WakeShapeAffectsPhysics == o.m_WakeShapeAffectsPhysics
                && blkEq(m_WakeShapeHeightScale, m_WakeShapeFlattenStrength) // f32*2
                // Shore waves (issue #1033). The bool is compared on its own for
                // the padding reason above; the four floats are contiguous.
                && m_ShoreWavesEnabled == o.m_ShoreWavesEnabled
                && blkEq(m_ShoreBreakerIndex, m_ShoreFoamFadeEnd) // f32*4
                // Foam advection (issue #1034). Bool on its own, floats as one
                // block — the same padding rule as every group above.
                && m_FoamAdvectionEnabled == o.m_FoamAdvectionEnabled
                && blkEq(m_FoamAdvectionIntensity, m_FoamAdvectionDrift) // f32*4
                // Spray (issue #1034). Bool on its own, floats as one block —
                // the same padding rule as every group above.
                && m_SprayEnabled == o.m_SprayEnabled
                && blkEq(m_SprayThreshold, m_SprayParticleSize) // f32*6
                // Rain ripples (issue #1034). Bool on its own, floats as one
                // block — the same padding rule as every group above.
                && m_RainRipplesEnabled == o.m_RainRipplesEnabled
                && blkEq(m_RainRippleStrength, m_RainRippleFadeEnd); // f32*3
            // clang-format on
        }

        WaterComponent(const WaterComponent& other)
        {
            CopySerializedStateFrom(other);
            // Runtime state intentionally NOT copied — force rebuild
        }
        WaterComponent& operator=(const WaterComponent& other)
        {
            if (this != &other)
            {
                CopySerializedStateFrom(other);
                m_WaterMesh = nullptr;
                m_NeedsRebuild = true;
            }
            return *this;
        }
        WaterComponent(WaterComponent&&) noexcept = default;
        WaterComponent& operator=(WaterComponent&&) noexcept = default;

      private:
        void CopySerializedStateFrom(const WaterComponent& src)
        {
            m_WorldSizeX = src.m_WorldSizeX;
            m_WorldSizeZ = src.m_WorldSizeZ;
            m_WaveAmplitude = src.m_WaveAmplitude;
            m_WaveFrequency = src.m_WaveFrequency;
            m_WaveSpeed = src.m_WaveSpeed;
            m_WaveDir0 = src.m_WaveDir0;
            m_WaveSteepness0 = src.m_WaveSteepness0;
            m_Wavelength0 = src.m_Wavelength0;
            m_WaveDir1 = src.m_WaveDir1;
            m_WaveSteepness1 = src.m_WaveSteepness1;
            m_Wavelength1 = src.m_Wavelength1;
            m_WaterColor = src.m_WaterColor;
            m_DeepColor = src.m_DeepColor;
            m_Transparency = src.m_Transparency;
            m_Reflectivity = src.m_Reflectivity;
            m_FresnelPower = src.m_FresnelPower;
            m_SpecularIntensity = src.m_SpecularIntensity;
            m_GridResolutionX = src.m_GridResolutionX;
            m_GridResolutionZ = src.m_GridResolutionZ;
            m_Enabled = src.m_Enabled;
            m_NormalMapScrollDir0 = src.m_NormalMapScrollDir0;
            m_NormalMapScrollDir1 = src.m_NormalMapScrollDir1;
            m_NormalMapScrollSpeed0 = src.m_NormalMapScrollSpeed0;
            m_NormalMapScrollSpeed1 = src.m_NormalMapScrollSpeed1;
            m_NormalMapTiling = src.m_NormalMapTiling;
            m_NoiseIntensity = src.m_NoiseIntensity;
            m_NormalMap0 = src.m_NormalMap0;
            m_NormalMap1 = src.m_NormalMap1;
            m_NoiseTexture = src.m_NoiseTexture;
            m_RefractionEnabled = src.m_RefractionEnabled;
            m_DepthSofteningDistance = src.m_DepthSofteningDistance;
            m_RefractionDistortion = src.m_RefractionDistortion;
            m_RefractionHeightFactor = src.m_RefractionHeightFactor;
            m_RefractionColor = src.m_RefractionColor;
            m_FoamTexture = src.m_FoamTexture;
            m_FoamHeightStart = src.m_FoamHeightStart;
            m_FoamFadeDistance = src.m_FoamFadeDistance;
            m_FoamTiling = src.m_FoamTiling;
            m_FoamBrightness = src.m_FoamBrightness;
            m_FoamAngleExponent = src.m_FoamAngleExponent;
            m_ShorelineFoamPower = src.m_ShorelineFoamPower;
            m_FoamCoverage = src.m_FoamCoverage;
            // Boat / actor wake foam (issue #967). Missing from THIS list is not
            // a serializer bug and scene YAML keeps round-tripping perfectly:
            // Scene::Copy runs on every Play/Simulate entry and every duplicate,
            // so the authored value would simply revert to its default the
            // moment you press Play.
            m_WakeFoamEnabled = src.m_WakeFoamEnabled;
            m_WakeFoamIntensity = src.m_WakeFoamIntensity;
            m_WakeFoamHalfLife = src.m_WakeFoamHalfLife;
            m_WakeFoamFadeStart = src.m_WakeFoamFadeStart;
            m_WakeFoamFadeEnd = src.m_WakeFoamFadeEnd;
            m_SSSColor = src.m_SSSColor;
            m_SSSIntensity = src.m_SSSIntensity;
            m_SSREnabled = src.m_SSREnabled;
            m_SSRMaxSteps = src.m_SSRMaxSteps;
            m_SSRStepSize = src.m_SSRStepSize;
            m_SSRMaxDistance = src.m_SSRMaxDistance;
            m_SSRThickness = src.m_SSRThickness;
            m_TessellationFactor = src.m_TessellationFactor;
            m_TessellationEnabled = src.m_TessellationEnabled;
            m_TessMinDistance = src.m_TessMinDistance;
            m_TessMaxDistance = src.m_TessMaxDistance;
            m_ProjectedGridEnabled = src.m_ProjectedGridEnabled;
            m_UnderwaterFogColor = src.m_UnderwaterFogColor;
            m_UnderwaterFogDensity = src.m_UnderwaterFogDensity;
            m_UnderwaterRefractionStrength = src.m_UnderwaterRefractionStrength;
            m_UnderwaterRefractionScale = src.m_UnderwaterRefractionScale;
            m_UnderwaterRefractionSpeed = src.m_UnderwaterRefractionSpeed;
            m_UnderwaterChromaticStrength = src.m_UnderwaterChromaticStrength;
            m_CausticsIntensity = src.m_CausticsIntensity;
            m_CausticsScale = src.m_CausticsScale;
            m_CausticsSpeed = src.m_CausticsSpeed;
            m_CausticsMaxDepth = src.m_CausticsMaxDepth;
            m_CausticsColor = src.m_CausticsColor;
            m_GodRayIntensity = src.m_GodRayIntensity;
            m_GodRayDecay = src.m_GodRayDecay;
            m_GodRayDensity = src.m_GodRayDensity;
            m_GodRayWeight = src.m_GodRayWeight;
            m_GodRayColor = src.m_GodRayColor;
            m_GodRaySamples = src.m_GodRaySamples;
            m_GodRayDappleFloor = src.m_GodRayDappleFloor;
            m_GodRaySunFalloff = src.m_GodRaySunFalloff;
            m_RenderFromBelow = src.m_RenderFromBelow;
            m_UseFFT = src.m_UseFFT;
            m_FFTResolution = src.m_FFTResolution;
            m_FFTPatchSize = src.m_FFTPatchSize;
            m_FFTWindSpeed = src.m_FFTWindSpeed;
            m_FFTWindDirection = src.m_FFTWindDirection;
            m_FFTAmplitude = src.m_FFTAmplitude;
            m_FFTChoppiness = src.m_FFTChoppiness;
            m_FFTHeightScale = src.m_FFTHeightScale;
            m_FFTSeed = src.m_FFTSeed;
            m_FFTUseGpuCompute = src.m_FFTUseGpuCompute;
            m_FFTCascades = src.m_FFTCascades;
            m_FFTSpectrumType = src.m_FFTSpectrumType;
            m_FFTJonswapGamma = src.m_FFTJonswapGamma;
            m_FFTJonswapFetch = src.m_FFTJonswapFetch;
            m_WakeShapeEnabled = src.m_WakeShapeEnabled;
            m_WakeShapeAffectsPhysics = src.m_WakeShapeAffectsPhysics;
            m_WakeShapeHeightScale = src.m_WakeShapeHeightScale;
            m_WakeShapeFlattenStrength = src.m_WakeShapeFlattenStrength;
            m_ShoreWavesEnabled = src.m_ShoreWavesEnabled;
            m_ShoreBreakerIndex = src.m_ShoreBreakerIndex;
            m_ShoreFoamGain = src.m_ShoreFoamGain;
            m_ShoreFoamFadeStart = src.m_ShoreFoamFadeStart;
            m_ShoreFoamFadeEnd = src.m_ShoreFoamFadeEnd;
            m_FoamAdvectionEnabled = src.m_FoamAdvectionEnabled;
            m_FoamAdvectionIntensity = src.m_FoamAdvectionIntensity;
            m_FoamAdvectionHalfLife = src.m_FoamAdvectionHalfLife;
            m_FoamAdvectionThreshold = src.m_FoamAdvectionThreshold;
            m_FoamAdvectionDrift = src.m_FoamAdvectionDrift;
            m_SprayEnabled = src.m_SprayEnabled;
            m_SprayThreshold = src.m_SprayThreshold;
            m_SprayRate = src.m_SprayRate;
            m_SprayRadius = src.m_SprayRadius;
            m_SprayLaunchSpeed = src.m_SprayLaunchSpeed;
            m_SprayLifetime = src.m_SprayLifetime;
            m_SprayParticleSize = src.m_SprayParticleSize;
            m_RainRipplesEnabled = src.m_RainRipplesEnabled;
            m_RainRippleStrength = src.m_RainRippleStrength;
            m_RainRippleFadeStart = src.m_RainRippleFadeStart;
            m_RainRippleFadeEnd = src.m_RainRippleFadeEnd;
            // Planar reflections were missing from this list while operator==
            // compared them — the exact asymmetry the comment on m_WakeFoamEnabled
            // above warns about. Scene::Copy runs on every Play/Simulate entry, so
            // an authored mirror surface silently reverted to "off" the moment you
            // pressed Play (and on every DuplicateEntity), while round-tripping
            // through scene YAML perfectly the whole time.
            m_PlanarReflectionsEnabled = src.m_PlanarReflectionsEnabled;
            m_PlanarReflectionIntensity = src.m_PlanarReflectionIntensity;
            m_PlanarReflectionDistortion = src.m_PlanarReflectionDistortion;
        }
    };

    // Archimedes buoyancy for a dynamic Rigidbody3D floating on a WaterComponent
    // surface. The BuoyancySystem samples the Gerstner wave field (WaterSurface,
    // the CPU mirror of Water.glsl) at eight corner probes derived from
    // m_ProbeExtents, applies an upward force per submerged probe (which yields a
    // self-righting torque because the forces act at the corners), and damps
    // bobbing/rocking with submerged linear + angular drag. See
    // docs/design/water-ocean.md §5.1.
    //
    // Trivially copyable on purpose: the editor's DrawComponent undo path uses a
    // byte-wise memcmp for trivially-copyable components, so no operator== is
    // needed (and we avoid float == which the coding rules forbid).
    struct BuoyancyComponent
    {
        bool m_Enabled = true;

        // Local-space half-extents of the buoyancy box (the 8 corners become the
        // submersion probes). Default matches a 1 m cube; pick values close to the
        // body's collider so the displaced-volume estimate is sensible.
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 1000.0f)
        glm::vec3 m_ProbeExtents = { 0.5f, 0.5f, 0.5f };

        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 100000.0f)
        f32 m_FluidDensity = 1000.0f; ///< kg/m^3 (fresh water ~1000). Body floats when its mass < density * boxVolume.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_BuoyancyScale = 1.0f; ///< global multiplier on the Archimedes force (tuning / artistic control)
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_LinearDrag = 0.8f; ///< submerged linear drag coefficient (damps vertical bobbing)
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_AngularDrag = 0.5f; ///< submerged angular drag coefficient (damps rocking)
        OLO_SERIALIZE(Clamp, Min = 0.001f, Max = 100.0f)
        f32 m_SubmergenceRamp = 0.25f; ///< metres over which a probe ramps dry -> fully wet (smooths the waterline)
    };

    struct SnowDeformerComponent
    {
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 50.0f)
        f32 m_DeformRadius = 0.5f; // World-space radius of the deformation stamp
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_DeformDepth = 0.1f; // How deep the deformer stamps into snow (meters)
        OLO_SERIALIZE(Clamp, Min = 0.1f, Max = 10.0f)
        f32 m_FalloffExponent = 2.0f; // Radial falloff curve (1=linear, 2=quadratic)
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_CompactionFactor = 0.5f; // 0=full removal, 1=compact only (no displacement)
        bool m_EmitEjecta = true;      // Emit snow puff particles on deformation
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;

        SnowDeformerComponent() = default;
        SnowDeformerComponent(const SnowDeformerComponent&) = default;
        SnowDeformerComponent& operator=(const SnowDeformerComponent&) = default;
        SnowDeformerComponent(SnowDeformerComponent&&) noexcept = default;
        SnowDeformerComponent& operator=(SnowDeformerComponent&&) noexcept = default;

        auto operator==(const SnowDeformerComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(SnowDeformerComponent) == 20, "SnowDeformerComponent must have no padding: see BitwiseEqualLayoutTest");

    // ── Virtualized geometry (Nanite-style cluster LOD DAG, issue #629) ──

    /// Renders a MeshSource through the virtualized-geometry cluster pipeline:
    /// the mesh is baked into a cluster LOD DAG (offline via the cook, or
    /// on-demand at first sight) and drawn by the GPU-driven
    /// VirtualGeometryPass with per-cluster view-dependent LOD selection and
    /// culling. Deferred rendering path only. The entity's MaterialComponent
    /// (or the default material) supplies surface shading, exactly like
    /// MeshComponent.
    struct VirtualMeshComponent
    {
        // Members ordered 8-byte, 4-byte, 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.
        AssetHandle m_MeshSource = 0; // MeshSource asset baked into the cluster DAG
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 64.0f)
        f32 m_ErrorThresholdPixels = 1.0f; // screen-space error target for the DAG cut
        bool m_Enabled = true;
        bool m_CastShadows = true;
        // Baked-GI receiver flag (issue #867). One VirtualMeshComponent is one
        // MeshSource and therefore one unwrap and one region, so its sub-key is
        // 0 like the classic path's. Takes a byte from Pad0 below, so the
        // component's pinned 16-byte no-hole layout is unchanged.
        bool m_LightmapStatic = false;
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;

        VirtualMeshComponent() = default;
        VirtualMeshComponent(const VirtualMeshComponent&) = default;
        VirtualMeshComponent& operator=(const VirtualMeshComponent&) = default;
        VirtualMeshComponent(VirtualMeshComponent&&) noexcept = default;
        VirtualMeshComponent& operator=(VirtualMeshComponent&&) noexcept = default;

        auto operator==(const VirtualMeshComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(VirtualMeshComponent) == 16, "VirtualMeshComponent must have no padding: see BitwiseEqualLayoutTest");

    // ── Groom curve preview (issue #1232) ────────────────────────────────
    //
    // Places an imported groom in a scene and draws its STATIC DEBUG PREVIEW —
    // strands, roots, per-group colour and root-to-tip direction. There is
    // deliberately no shading here: hair shading is #1246/#1247, and this
    // component's whole job is making import correctness visible before any of
    // that exists (see OloEngine/Groom/GroomPreview.h).
    //
    // Not annotated OLO_PROPERTY on purpose: these are editor visualisation
    // levers, not gameplay state, so C# scripts have no business toggling them.
    // Add the annotations when a groom grows runtime behaviour worth scripting.
    struct GroomComponent
    {
        // Members ordered 8-byte, 4-byte, 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.
        AssetHandle m_Groom = 0; // the cooked .ologroom asset

        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_RootMarkerSize = 0.01f; // world units; 0 falls back to a bounds-relative size

        OLO_SERIALIZE(Clamp, Min = 1, Max = 200000)
        u32 m_MaxPreviewStrands = 2000; // a debug line is a command packet — see GroomPreview.h

        // ── Production strand rendering (issue #1246) ──────────────────
        //
        // Separate knobs from the preview ones above, deliberately. The two
        // are different renderers answering different questions, and one
        // shared "strand count" would make turning the diagnostic down also
        // turn the coat down. Criterion 4 is that diagnostic curve rendering
        // is not advertised as a finished quality tier; keeping their controls
        // apart is half of what makes that true in the editor.

        OLO_SERIALIZE(Clamp, Min = 1, Max = 8000000)
        u32 m_MaxRenderStrands = 100000; // ribbon geometry budget — see GroomStrandMesh.h

        // A long, dense coat can reach this budget before its strand cap.
        // Expose both so authored fine fibres are not silently thinned and widened.
        OLO_SERIALIZE(Clamp, Min = 1, Max = 8000000)
        u32 m_MaxRenderSegments = 2000000;

        // Multiplies the cooked object-space DIAMETERS. An authoring lever for
        // a groom exported at a different unit scale, not a quality knob: at
        // 1.0 a 70 um hair is 70 um, which is what the coverage comparison was
        // run at (docs/analysis/groom-strand-visibility-1246.md).
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 100.0f)
        f32 m_WidthScale = 1.0f;

        // Neutral albedo. #1246 renders an UNLIT coat on purpose — fibre
        // scattering is #1247 — so this is the only colour in play.
        glm::vec3 m_StrandColor{ 0.55f, 0.48f, 0.42f };

        bool m_ShowPreview = true;
        bool m_ShowStrands = true;
        bool m_ShowRoots = true;
        bool m_ShowDirection = true;
        bool m_ColorByGroup = true;
        bool m_GuidesOnly = false;

        // Draw the production strands. Off by default so an existing scene
        // loads looking exactly as it did before this field existed — a groom
        // that silently changed renderer on load would make every committed
        // capture incomparable with the one beside it.
        bool m_RenderStrands = false;

        // The REQUESTED GroomCompositionMode. What the groom actually GETS is
        // SelectGroomComposition's answer, which depends on what the frame
        // resolved and is reported back in the inspector — see
        // Groom/GroomVisibility.h. Stored as a u8 rather than as the enum so
        // the component keeps its pinned, hole-free, trivially-copyable
        // layout; the range is validated on load rather than trusted.
        // REJECT, not Clamp: this is a discriminated mode index, so saturating
        // turns a corrupt value into a different VALID one. Clamp(0, 3) mapped
        // an authored `CompositionMode: 7` to 3 — WeightedBlendedOIT, a mode
        // that writes no depth — which the selection seam would then refuse for
        // the wrong reason. Reject leaves the constructor default instead.
        // ComponentReflection.h names exactly this case as the motivating one.
        OLO_SERIALIZE(Reject, Min = 0, Max = 3)
        u8 m_CompositionMode = static_cast<u8>(GroomCompositionMode::StochasticAlpha);

        GroomComponent() = default;
        GroomComponent(const GroomComponent&) = default;
        GroomComponent& operator=(const GroomComponent&) = default;
        GroomComponent(GroomComponent&&) noexcept = default;
        GroomComponent& operator=(GroomComponent&&) noexcept = default;

        auto operator==(const GroomComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomComponent) == 48, "GroomComponent must have no padding: see BitwiseEqualLayoutTest");

    // Optional overrides for soft scene intersections (#1614). Without this
    // component a coat uses a distance derived from its fibres and protects
    // its first quarter. Like the other groom authoring components, these
    // renderer controls are not a C#/Lua gameplay binding surface.
    struct GroomSoftIntersectionComponent
    {
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_FadeDistance = 0.0f; // world units; zero disables when Automatic is off
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_ProtectedRoot = 0.25f;
        bool m_Enabled = true;
        bool m_Automatic = true;
        OLO_SERIALIZE(Skip)
        u16 Pad0 = 0;

        auto operator==(const GroomSoftIntersectionComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomSoftIntersectionComponent) == 12);

    // Waterline-driven wet coats (#1615). The coat gets wet below the water it
    // stands in and under the scene's rain, and dries at its own rate; wet, it
    // darkens, turns glossy, loses its soft sheen and lies down clumped toward
    // gravity (Groom/GroomWetness.h). The last three fields are the state the
    // scene advances (GroomWetnessState) and are serialized, so an authored or
    // saved wet coat loads wet, and so the inspector can preview wetness in the
    // editor. Like the other groom components, a renderer authoring surface and
    // not a C#/Lua gameplay binding.
    struct GroomWetnessComponent
    {
        bool m_Enabled = true;
        // Find the water: every enabled WaterComponent whose surface spans the
        // coat's origin. Off, m_Waterline is the water surface's world height.
        bool m_AutomaticWaterline = true;
        OLO_SERIALIZE(Skip)
        u16 Pad0 = 0;
        f32 m_Waterline = 0.0f;
        // Half-width of the wet/dry edge, metres.
        OLO_SERIALIZE(Clamp, Min = 0.005f, Max = 1.0f)
        f32 m_Band = 0.04f;
        // The share of the weather's surface wetness the coat takes up.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_RainSoak = 0.6f;
        // 1/s toward soaked while in water (or rain), toward dry otherwise.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_SoakRate = 1.5f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_DryRate = 0.02f;
        // The response at full wetness (GroomWetResponse).
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 8.0f)
        f32 m_Darkening = 1.3f;
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 1.0f)
        f32 m_Gloss = 0.5f;
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 1.0f)
        f32 m_Sheen = 0.5f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_Flatten = 0.6f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 0.9f)
        f32 m_Shorten = 0.15f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_Clump = 0.5f;
        // The state: how soaked the coat is from the water, how high the water
        // reached on it (metres of world height above its origin, measured through
        // its transform's world-up row -- GroomWetnessAxis -- so a coat whose rig
        // is turned still soaks from its feet), and how wet
        // the rain has made it.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_Immersion = 0.0f;
        OLO_SERIALIZE(Clamp, Min = -1000000.0f, Max = 1000000.0f)
        f32 m_SoakedLine = -1000000.0f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_Rain = 0.0f;

        // THE AUTHORED FIELDS ONLY, bit for bit. The state above is the
        // simulation's output: the wetness system rewrites it every tick, and in
        // a whole-object comparison those writes became part of an inspector
        // edit and its undo command. It is still serialized (scene and
        // save-game); edits to it are just not undo entries.
        auto operator==(const GroomWetnessComponent& other) const -> bool
        {
            return m_Enabled == other.m_Enabled && m_AutomaticWaterline == other.m_AutomaticWaterline &&
                   Math::BitwiseEqual(m_Waterline, other.m_Waterline) && Math::BitwiseEqual(m_Band, other.m_Band) &&
                   Math::BitwiseEqual(m_RainSoak, other.m_RainSoak) && Math::BitwiseEqual(m_SoakRate, other.m_SoakRate) &&
                   Math::BitwiseEqual(m_DryRate, other.m_DryRate) && Math::BitwiseEqual(m_Darkening, other.m_Darkening) &&
                   Math::BitwiseEqual(m_Gloss, other.m_Gloss) && Math::BitwiseEqual(m_Sheen, other.m_Sheen) &&
                   Math::BitwiseEqual(m_Flatten, other.m_Flatten) && Math::BitwiseEqual(m_Shorten, other.m_Shorten) &&
                   Math::BitwiseEqual(m_Clump, other.m_Clump);
        }
    };

    // ── Groom surface binding (issue #1249) ──────────────────────
    //
    // Attaches the GroomComponent on this entity to a body surface, so the coat
    // follows skeletal bending and facial morphs instead of standing in its bind
    // pose while the character moves.
    //
    // A SEPARATE COMPONENT, NOT FIELDS ON GroomComponent, for three reasons and
    // the third is the one that decides it:
    //   * A groom is perfectly usable unbound (a coat on a prop, #1246's
    //     scenes), and a component that is always present but usually inert is
    //     a component whose absence means nothing.
    //   * GroomComponent's layout is PINNED at 48 bytes with a whole-object
    //     memcmp equality, and widening it revs the save-game format for every
    //     scene that has a groom in it, bound or not.
    //   * The binding is a RELATIONSHIP, and its natural lifetime is the pairing
    //     rather than the groom — removing the component is how a coat is
    //     unbound, which is one operation instead of clearing three fields.
    //
    // Runtime state lives in Scene, keyed by UUID, NOT here: the previous
    // frame's transforms, the history-reset bookkeeping and the target's last
    // known topology are per-frame working data, and keeping them out of the
    // component is what lets it stay trivially copyable, hole-free and
    // automatically serialized — the same split ClothComponent makes for its
    // weld offsets.
    //
    // Not annotated OLO_PROPERTY, and deliberately NOT registered in
    // LuaScriptGlue's component table either — the same decision GroomComponent
    // made, for the same reason. Which body a coat grows on is authoring state:
    // repointing it from a script mid-frame would mean a binding whose topology
    // check has to be re-run against an arbitrary mesh on an arbitrary tick, and
    // the honest answer for a script that wants a different coat is a different
    // entity. Stated here as a decision rather than left as an omission, because
    // the next reader's question is "was this forgotten?".
    struct GroomBindingComponent
    {
        // Members ordered 8-byte, 4-byte, 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// The cooked .ologroombinding. Zero means "bound to nothing", which is
        /// reported as GroomBindingRejectReason::NoBinding rather than treated
        /// as an unbound groom — a component that is present is a request.
        AssetHandle m_Binding = 0;

        /// The entity carrying the body this groom grows on — the one with the
        /// MeshComponent whose MeshSource the binding was built against. Zero
        /// means this entity's own mesh, which is the common authoring case for
        /// a groom parented under its character.
        UUID m_TargetEntity = 0;

        /// World-space distance a bound groom's target may jump in one frame
        /// before the previous-frame strand positions are thrown away.
        ///
        /// This is the TELEPORT half of the invalidation criterion, and it needs
        /// a number because a teleport is not otherwise distinguishable from
        /// very fast movement: both are a large delta between two poses. 5 m in
        /// one frame is 300 m/s at 60 fps — far above anything a character
        /// animates through and far below a level transition.
        ///
        /// The consequence of getting it wrong is asymmetric, which is why the
        /// default is generous rather than tight: too LOW throws history away
        /// during fast motion and costs a frame of motion blur, too HIGH smears
        /// the whole coat across the screen on a cut.
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 10000.0f)
        f32 m_TeleportDistance = 5.0f;

        /// Deform at all. Off leaves the coat at its bind pose, which is the
        /// A/B control every capture in this feature's evidence is measured
        /// against — not a performance switch.
        bool m_Enabled = true;

        /// Draw the binding preview: each bound root marked on the DEFORMED
        /// surface with its frame. The editor answer to "is this coat attached
        /// where I think it is", and the only view in which a root that is
        /// bound to the wrong triangle is visible before it is animated.
        bool m_ShowBindingPreview = false;

        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u8 Pad1 = 0;

        GroomBindingComponent() = default;
        GroomBindingComponent(const GroomBindingComponent&) = default;
        GroomBindingComponent& operator=(const GroomBindingComponent&) = default;
        GroomBindingComponent(GroomBindingComponent&&) noexcept = default;
        GroomBindingComponent& operator=(GroomBindingComponent&&) noexcept = default;

        auto operator==(const GroomBindingComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomBindingComponent) == 24,
                  "GroomBindingComponent must have no padding: see BitwiseEqualLayoutTest");

    // ── Groom fibre scattering (issue #1247) ─────────────────────
    //
    // The fibre BCSDF's authored parameters. Every field's meaning, and the
    // measurements behind the defaults, are in Groom/GroomFibreScattering.h;
    // this is the authoring surface for them.
    //
    // A SEPARATE COMPONENT, NOT FIELDS ON GroomComponent, for the same three
    // reasons GroomBindingComponent is one, and the first is the one that
    // decides it here:
    //   * ITS ABSENCE IS THE #1246 BEHAVIOUR. A groom with no fibre material
    //     renders the neutral root-to-tip ramp the visibility slice shipped, so
    //     every capture committed by #1246 still means what it meant and every
    //     existing scene loads looking exactly as it did. A component that was
    //     always present but usually inert could not say that.
    //   * GroomComponent's layout is PINNED at 48 bytes with a whole-object
    //     memcmp, and widening it revs the save-game format for every scene
    //     with a groom in it, lit or not.
    //   * A material is a thing in its own right: removing the component is how
    //     a coat goes back to unlit, which is one operation rather than a mode
    //     field to remember to clear.
    //
    // ONE MATERIAL PER GROOM ENTITY, not per group. A cooked groom carries
    // groups (a scalp and its eyebrows are different groups), and a real
    // production shader gives each its own material. That is a deliberate
    // omission with a named reason rather than an oversight: per-group
    // materials need a per-group draw split in GroomRenderPass, which is a
    // change to the visibility slice's geometry cache and not to its shading.
    // Stated here so the next reader does not have to work out whether it was
    // considered.
    //
    // Not annotated OLO_PROPERTY and not registered with Lua, matching
    // GroomComponent and GroomBindingComponent. A coat's pigment is authoring
    // state; a script that wants a different coat wants a different entity.
    struct GroomFibreComponent
    {
        // Members ordered 4-byte then 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// The reflectance the coat should end up with, in PigmentMode
        /// BaseColor. Inverted to an absorption through Chiang's fit, which is
        /// what folds multiple scattering into the answer — see
        /// GroomFibreSigmaAFromColor.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        glm::vec3 m_BaseColor{ 0.42f, 0.26f, 0.14f };

        /// Raw sigma_a, in PigmentMode Absorption. Per fibre DIAMETER and
        /// dimensionless, so it does not change with strand width.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 32.0f)
        glm::vec3 m_Absorption{ 0.84f, 1.39f, 2.74f };

        /// Pigment concentrations, in PigmentMode Melanin — the mode with a
        /// physical meaning. Measured spectra, so these numbers are comparable
        /// with published hair data: 1.3 / 0 is dark brown, 0.1 / 0.05 a pale
        /// blonde, 0.35 / 1.4 red.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 8.0f)
        f32 m_Eumelanin = 1.3f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 8.0f)
        f32 m_Pheomelanin = 0.0f;

        /// How far the highlight smears ALONG the fibre.
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 1.0f)
        f32 m_LongitudinalRoughness = 0.3f;

        /// How far each lobe smears AROUND the fibre. Also drives how much
        /// multiple scattering the BaseColor inversion assumes, which is why
        /// moving it shifts the colour slightly — that coupling is physical.
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 1.0f)
        f32 m_AzimuthalRoughness = 0.3f;

        /// Cuticle scale tilt, degrees. Separates the R and TRT highlights by
        /// 2*alpha and -4*alpha respectively; zero looks like plastic.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 15.0f)
        f32 m_TiltDegrees = 2.0f;

        /// Keratin is 1.55.
        OLO_SERIALIZE(Clamp, Min = 1.01f, Max = 3.0f)
        f32 m_IndexOfRefraction = 1.55f;

        /// A plain exposure multiplier, applied after the energy check rather
        /// than inside it — so turning it up is visibly a lighting decision and
        /// not a claim about the fibre.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 64.0f)
        f32 m_Intensity = 1.0f;

        /// h-quadrature order. 4 is the measured default: it reproduces the
        /// converged far field to 0.18 relative RMS with an azimuthal
        /// smoothness within 5-17 % of the truth, and the error falls roughly
        /// linearly in cost from there. docs/analysis/groom-fibre-scattering-1247.md
        /// is the table.
        OLO_SERIALIZE(Clamp, Min = 1, Max = 32)
        u32 m_HSamples = 4;

        /// GroomFibrePigmentMode. Stored as a u8 so the component keeps its
        /// pinned, hole-free, trivially-copyable layout.
        ///
        /// REJECT, not Clamp: this is a discriminated mode index, so saturating
        /// turns a corrupt value into a DIFFERENT valid one and the coat
        /// renders a colour nobody authored. Same reasoning, and the same
        /// reference, as GroomComponent::m_CompositionMode.
        OLO_SERIALIZE(Reject, Min = 0, Max = 3)
        u8 m_PigmentMode = static_cast<u8>(GroomFibrePigmentMode::Melanin);

        /// GroomFibreDebugMode — which contribution the pass renders. The
        /// separated lobes are acceptance criterion 3's diagnostic output, and
        /// they are the only way to tell a too-dim TT from a too-bright TRT.
        /// Reject for the same reason as above. Max is the last enumerator,
        /// MultipleScattering (6); ComponentRoundTrip's
        /// GroomFibreComponentKeepsEveryDebugMode pins the two together.
        OLO_SERIALIZE(Reject, Min = 0, Max = 6)
        u8 m_DebugMode = static_cast<u8>(GroomFibreDebugMode::Full);

        /// Light the coat at all. Off renders #1246's neutral ramp, which is
        /// the A/B control every capture in this feature's evidence is measured
        /// against — not a performance switch.
        bool m_Enabled = true;

        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;

        GroomFibreComponent() = default;
        GroomFibreComponent(const GroomFibreComponent&) = default;
        GroomFibreComponent& operator=(const GroomFibreComponent&) = default;
        GroomFibreComponent(GroomFibreComponent&&) noexcept = default;
        GroomFibreComponent& operator=(GroomFibreComponent&&) noexcept = default;

        auto operator==(const GroomFibreComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomFibreComponent) == 60,
                  "GroomFibreComponent must have no padding: see BitwiseEqualLayoutTest");

    /// The authored fields as the scattering model wants them. The ONE place
    /// the component becomes model input, so the renderer, a test and the
    /// editor preview cannot each interpret the fields slightly differently.
    [[nodiscard]] inline GroomFibreAuthoring MakeGroomFibreAuthoring(const GroomFibreComponent& component) noexcept
    {
        GroomFibreAuthoring authored;
        authored.PigmentMode = IsValidGroomFibrePigmentMode(static_cast<i32>(component.m_PigmentMode))
                                   ? static_cast<GroomFibrePigmentMode>(component.m_PigmentMode)
                                   : GroomFibrePigmentMode::Melanin;
        authored.Eumelanin = component.m_Eumelanin;
        authored.Pheomelanin = component.m_Pheomelanin;
        authored.BaseColor = component.m_BaseColor;
        authored.Absorption = component.m_Absorption;
        authored.LongitudinalRoughness = component.m_LongitudinalRoughness;
        authored.AzimuthalRoughness = component.m_AzimuthalRoughness;
        authored.TiltDegrees = component.m_TiltDegrees;
        authored.IndexOfRefraction = component.m_IndexOfRefraction;
        authored.Intensity = component.m_Intensity;
        authored.HSamples = component.m_HSamples;
        // SANITIZED HERE, not at the point of use. Scene YAML, a save game and
        // the MCP write path all reach the component directly, and only this
        // function stands between any of them and a NaN in a pow().
        return SanitizeGroomFibreAuthoring(authored);
    }

    // ── Dense-coat self-shadowing (issue #1248) ──────────────────────────
    //
    // How much of this coat sits between each of its own strands and each
    // light. A SEPARATE COMPONENT from GroomFibreComponent for the same reason
    // that one is separate from GroomComponent: its ABSENCE is the previous
    // slice's picture. A groom without this component renders #1247's coat —
    // every strand lit as if it were alone — which is what keeps the captures
    // those issues committed meaning what they meant.
    //
    // WHY NOT A FIELD ON ShadowSettings. Coat shadowing is a property of a
    // GROOM, not of the scene's lighting: two coats in one frame legitimately
    // want different resolutions and different update policies, and a
    // scene-level knob could not express that. ShadowSettings owns what the
    // LIGHT does. See GroomCoatShadowTechnique.h.
    struct GroomCoatShadowComponent
    {
        // Members ordered 4-byte then 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// Per-crossing extinction — how opaque one fibre is to direct light.
        /// DIMENSIONLESS: it describes ONE FIBRE, so 1.0 means a single crossing
        /// passes 1/e of the light through it.
        ///
        /// NOT THE PIGMENT, and that separation is the issue's scope note
        /// rather than a style choice. #1247's model already absorbs light
        /// INSIDE each fibre through sigma_a; this is the purely geometric
        /// occlusion BETWEEN fibres. Deriving one from the other would apply
        /// the pigment twice and darken every coloured coat.
        ///
        /// THE DEFAULT MOVED 1.0 -> 4.0 IN #1360, and it is a re-authoring
        /// rather than a taste change. Until then the transmittance was
        /// exp(-kappa * tau), which treats the crossing count as deterministic;
        /// it is now exp(-tau * (1 - exp(-kappa))), the mean over the footprint,
        /// so the same authored number attenuates LESS — at kappa = 1 a crossing
        /// costs 1 - 1/e = 0.63 of an e-fold rather than a whole one. Measured
        /// on the evidence coat, the 6000-strand arm went from -510 380 summed
        /// luma to +22 955, i.e. it stopped reading as shadowed at all.
        ///
        /// 4.0 IS THE KNEE OF A MEASURED SWEEP, not a round number. The dense
        /// arm reaches -487 404 at 4.0 against an asymptote of -513 403, so 4.0
        /// buys 94.9% of all the darkening there is; 6.0 buys 99.3% and 16.0
        /// adds 0.7% more, which is a slider with nothing left in it. The
        /// saturation is the model's, not the renderer's: transmittance floors
        /// at exp(-tau) because a coat of opaque fibres still passes light
        /// wherever the footprint crossed nothing.
        ///
        /// A SCENE AUTHORED BEFORE #1360 KEEPS ITS OWN VALUE and will render
        /// brighter. That is the correction landing, not a regression — but a
        /// dense coat authored at 1.0 wants re-judging against 4.0.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 16.0f)
        f32 m_Kappa = 4.0f;

        /// Voxels along the volume's longest axis, at LOD 0.
        ///
        /// 64 IS MEASURED, not a round number, and FINER IS WORSE. Below about
        /// two strand spacings a voxel holds one strand or none, so what it
        /// stores is a sample rather than an average and the volume aliases
        /// against the coat: 128 scored worse than 64 on the reference pelt
        /// while costing eight times the memory. The sweep is table "finding 1"
        /// in docs/analysis/groom-coat-self-shadowing-1248.md.
        OLO_SERIALIZE(Clamp, Min = 8, Max = 256)
        u32 m_Resolution = 64;

        /// March step in VOXELS.
        ///
        /// 3 IS MEASURED TOO, and a coarser march is not a quality compromise:
        /// it was at or within noise of the error minimum on both reference
        /// coats and cost a third of the taps of a one-voxel march, because the
        /// volume's error is a systematic bias rather than quadrature. Past
        /// about four it degrades sharply on a dense coat.
        OLO_SERIALIZE(Clamp, Min = 0.25f, Max = 8.0f)
        f32 m_StepVoxels = 3.0f;

        /// Halvings the shadow LOD may apply as the coat shrinks on screen.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 6)
        u32 m_MaxLodSteps = 3;

        /// Apparent coat size, in pixels of the frame's height, at which LOD 0
        /// is used.
        OLO_SERIALIZE(Clamp, Min = 16.0f, Max = 4096.0f)
        f32 m_PixelSizeForLod0 = 512.0f;

        /// Resolution floor. Below it the volume resolves nothing and the coat
        /// falls back to unshadowed WITH A COUNTED REASON, rather than marching
        /// a 4-cubed grid to produce noise at full price.
        OLO_SERIALIZE(Clamp, Min = 4, Max = 64)
        u32 m_MinResolution = 8;

        /// GroomCoatShadow::CoatShadowMode. Stored as a u8 so the component
        /// keeps its pinned, hole-free, trivially-copyable layout.
        ///
        /// REJECT, not Clamp: this is a discriminated mode index, so saturating
        /// turns a corrupt value into a DIFFERENT valid one and the coat is
        /// shadowed by a representation nobody authored. Same reasoning, and
        /// the same reference, as GroomComponent::m_CompositionMode.
        ///
        /// Anisotropic by default because it is what the bake-off selected: it
        /// is the most accurate candidate in every case measured.
        OLO_SERIALIZE(Reject, Min = 0, Max = 3)
        u8 m_Mode = static_cast<u8>(GroomCoatShadow::CoatShadowMode::AnisotropicDensityVolume);

        /// Shadow the coat at all. Off renders #1247's unshadowed coat, which
        /// is the A/B control every capture in this feature's evidence is
        /// measured against — not a performance switch.
        bool m_Enabled = true;

        /// Dual scattering (#1533): what the coat's other fibres pass on — the
        /// light they forward and the light they scatter back. Needs the volume
        /// above to count them, so it does nothing with m_Enabled off. Off is
        /// #1248's picture, every crossing an opaque, colourless occluder: the
        /// A/B control for the transport, and the arm #1248's own occlusion
        /// evidence is measured on.
        bool m_MultipleScattering = true;

        /// Bake the volume ONCE, from the coat at rest, and look each fragment
        /// up at its own bind-pose point with the light turned back through its
        /// root's motion (#1533), instead of rebaking from the drawn pose as the
        /// body moves (#1426). Exact for everything the body carries whole -- a
        /// turning head, a wagging tail, a limb through its stride -- and free
        /// after the first frame. A bias where a limb moves AGAINST its
        /// neighbours: their fur shadows each other as it did at rest. The pose
        /// bake costs a CPU pose of every segment each frame and a rebuild each
        /// time the coat drifts half a voxel, which on a dense coat is the
        /// frame. Only a GPU-deformed coat carries each vertex's bind point, so
        /// any other keeps the pose bake.
        bool m_BakeAtRest = false;

        GroomCoatShadowComponent() = default;
        GroomCoatShadowComponent(const GroomCoatShadowComponent&) = default;
        GroomCoatShadowComponent& operator=(const GroomCoatShadowComponent&) = default;
        GroomCoatShadowComponent(GroomCoatShadowComponent&&) noexcept = default;
        GroomCoatShadowComponent& operator=(GroomCoatShadowComponent&&) noexcept = default;

        auto operator==(const GroomCoatShadowComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomCoatShadowComponent) == 28,
                  "GroomCoatShadowComponent must have no padding: see BitwiseEqualLayoutTest");

    // ── Groom representation LOD (issue #1252) ───────────────────
    //
    // Which representation this groom is drawn as at a distance, and how far
    // each of its three budgets scales down.
    //
    // A SEPARATE COMPONENT, for the three reasons GroomBindingComponent lists
    // and with the same one deciding it: GroomComponent's layout is PINNED at
    // 48 bytes with a whole-object memcmp equality, and widening it revs the
    // save-game format for every scene that has a groom in it, LODded or not.
    // Its ABSENCE is the pre-#1252 behaviour — every strand the static budget
    // affords, at every distance — so a scene authored before this existed
    // renders exactly as it did, and every capture the earlier groom issues
    // committed still means what it meant.
    //
    // THE POLICY IS AUTHORED HERE AND THE STATE LIVES IN Scene, keyed by UUID.
    // The hysteresis counters are per-frame working data and keeping them out
    // of the component is what lets it stay trivially copyable, hole-free and
    // automatically serialized — the same split GroomBindingComponent makes for
    // its previous-frame transforms, and the same reason.
    //
    // Not annotated OLO_PROPERTY and not registered in LuaScriptGlue, matching
    // every other groom component. Which LOD ladder a coat climbs is authoring
    // state; a script repointing it mid-frame would move a hand-over threshold
    // under a hysteresis that has already committed to a tier. Stated as a
    // decision rather than left as an omission, because the next reader's
    // question is "was this forgotten?".
    struct GroomLodComponent
    {
        // Members ordered 4-byte then 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// Apparent size, in pixels of the frame's height, BELOW which this
        /// groom hands over to its cooked card level. A groom with no card
        /// level stays on strands and reports LevelNotCooked.
        OLO_SERIALIZE(Clamp, Min = 0.5f, Max = 16384.0f)
        f32 m_CardPixelSize = 256.0f;

        /// Apparent size below which the SHELL tier would be selected. It is
        /// not a tier this engine ships — the measured comparison in
        /// docs/analysis/groom-representation-lod-1252.md did not select it —
        /// so a coat below this is drawn on cards and says so by name. The
        /// field exists because the refusal is then a gathered input like every
        /// other, and shipping a shell later is one producer change.
        OLO_SERIALIZE(Clamp, Min = 0.5f, Max = 16384.0f)
        f32 m_MeshPixelSize = 48.0f;

        /// Fraction the held tier's threshold slides by. The dead band a
        /// transition can happen in is twice this, so a camera whose travel is
        /// narrower than 2 x this x the threshold cannot flip the coat back and
        /// forth at all. 0 disables the band and leaves only the frame hold.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 0.5f)
        f32 m_Hysteresis = 0.15f;

        /// Cap on the width compensation. Past about 8x a strand reads as a
        /// flat band rather than a fibre, so beyond the cap the coat genuinely
        /// thins out — and the inspector shows the achieved compensation next
        /// to the cap rather than clamping it silently.
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 32.0f)
        f32 m_MaxWidthCompensation = 8.0f;

        /// Apparent size at and above which each budget runs at full rate.
        /// THREE numbers, not one, because criterion 3 is that the three scale
        /// down INDEPENDENTLY: simulation is authored to start earlier than
        /// visibility because a coat whose guides thin out looks unchanged
        /// until it moves, while one whose strands thin out is visible standing
        /// still.
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 16384.0f)
        f32 m_VisibilityFullPixelSize = 512.0f;
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 16384.0f)
        f32 m_SimulationFullPixelSize = 384.0f;
        OLO_SERIALIZE(Clamp, Min = 1.0f, Max = 16384.0f)
        f32 m_ShadowFullPixelSize = 512.0f;

        /// Consecutive frames a COARSER request must persist before it is
        /// taken. Refining is immediate. A camera alternating every frame never
        /// accumulates the run this needs, so it never coarsens at all.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 600)
        u32 m_HoldFrames = 4;

        /// Halvings each budget may apply. The shadow axis BIASES
        /// GroomCoatShadowComponent's own LOD rather than replacing it, so its
        /// steps add to that policy's.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 16)
        u32 m_VisibilitySteps = 4;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 16)
        u32 m_SimulationSteps = 4;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 16)
        u32 m_ShadowSteps = 3;

        /// Scale the coat by distance at all. Off is the A/B control every
        /// capture in this feature's evidence is measured against — and it
        /// RESETS the hysteresis state, so turning it off is the same picture
        /// every time rather than whichever tier the camera last left behind.
        bool m_Enabled = true;

        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u8 Pad1 = 0;
        OLO_SERIALIZE(Skip)
        u8 Pad2 = 0;

        GroomLodComponent() = default;
        GroomLodComponent(const GroomLodComponent&) = default;
        GroomLodComponent& operator=(const GroomLodComponent&) = default;
        GroomLodComponent(GroomLodComponent&&) noexcept = default;
        GroomLodComponent& operator=(GroomLodComponent&&) noexcept = default;

        auto operator==(const GroomLodComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomLodComponent) == 48,
                  "GroomLodComponent must have no padding: see BitwiseEqualLayoutTest");

    // ── Groom scene-shadow routing (issue #1323) ─────────────────
    //
    // Whether this groom takes part in the engine's shadow TECHNIQUES, in each
    // direction: hair casting onto the body and the scene, and the body and the
    // scene casting onto hair.
    //
    // A SEPARATE COMPONENT, for the three reasons GroomBindingComponent lists
    // and with the same one deciding it: GroomComponent's layout is PINNED at
    // 48 bytes with a whole-object memcmp equality, and widening it revs the
    // save-game format for every scene that has a groom in it, routed or not.
    //
    // ITS ABSENCE IS THE PRE-#1323 BEHAVIOUR — a coat that casts no shadow and
    // is lit as if it stood in the open — so a scene authored before this
    // existed renders exactly as it did, and every capture #1246 through #1252
    // committed still means what it meant. That is the same rule the coat, the
    // binding, the simulation and the LOD components follow, and here it is
    // load-bearing rather than polite: a groom that started casting on load
    // would change every committed groom evidence PNG at once.
    //
    // THE TWO DIRECTIONS ARE INDEPENDENT FIELDS ON PURPOSE. They are different
    // mechanisms that fail differently — casting is a caster family in
    // ShadowRenderPass and shows up as a shadow on the BODY, receiving is a
    // cascade lookup in GroomStrand.glsl and shows up as a coat that goes dark
    // in shade — so being able to turn one off is what makes an A/B of the
    // other a measurement rather than a picture of both.
    //
    // Not annotated OLO_PROPERTY and not registered in LuaScriptGlue, matching
    // every other groom component. Whether a coat casts is authoring state; a
    // script flipping it mid-frame would add or remove a caster family between
    // the shadow pass and the strand pass of the same frame. Stated as a
    // decision rather than left as an omission, because the next reader's
    // question is "was this forgotten?".
    struct GroomSceneShadowComponent
    {
        // Members ordered 4-byte then 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// The width floor, in TEXELS of the shadow target, a strand is
        /// rasterised at from the light.
        ///
        /// ONE TEXEL IS THE DERIVATION, NOT A TASTE. A 70 um hair against a
        /// cascade texel of a few centimetres projects to about a thousandth of
        /// a texel, so rasterised honestly it crosses a texel centre
        /// essentially never and an animal's whole coat casts nothing at all.
        /// The same argument groom-strand-visibility.md rule 2 makes for the
        /// main pass, three orders of magnitude coarser.
        ///
        /// ABOVE ONE IT IS AN AUTHORING LEVER for a coat whose shadow reads too
        /// thin at distance, and it costs occlusion: a widened strand casts an
        /// OPAQUE shadow, because a depth target has no alpha to weight and a
        /// hashed discard would be a stochastic technique with nothing to
        /// converge it. See Groom/GroomShadowWidening.h.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 16.0f)
        f32 m_ShadowWidthTexels = 1.0f;

        /// Rasterise this groom from the light — into the CSM cascades, the
        /// Virtual Shadow Map's clip levels and the local-light atlas alike.
        bool m_CastShadows = true;

        /// Sample the scene's shadow term in the strand shader, so a character
        /// standing in shade has a coat that is in shade too.
        bool m_ReceiveShadows = true;

        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u8 Pad1 = 0;

        GroomSceneShadowComponent() = default;
        GroomSceneShadowComponent(const GroomSceneShadowComponent&) = default;
        GroomSceneShadowComponent& operator=(const GroomSceneShadowComponent&) = default;
        GroomSceneShadowComponent(GroomSceneShadowComponent&&) noexcept = default;
        GroomSceneShadowComponent& operator=(GroomSceneShadowComponent&&) noexcept = default;

        auto operator==(const GroomSceneShadowComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomSceneShadowComponent) == 8,
                  "GroomSceneShadowComponent must have no padding: see BitwiseEqualLayoutTest");

    /// The authored width floor, sanitised. The ONE place this component's
    /// field becomes renderer input, for the reason MakeGroomCoatLodPolicy
    /// exists: OLO_SERIALIZE guards scene YAML and the deserialisers but NOT a
    /// direct MCP or native write, and this is the boundary those cross on the
    /// way to a DIVISOR in the shader's widening. A non-finite floor makes the
    /// half width NaN and the coat vanishes from every shadow map with nothing
    /// logged.
    [[nodiscard]] inline f32 MakeGroomShadowWidthTexels(const GroomSceneShadowComponent& component) noexcept
    {
        if (!std::isfinite(component.m_ShadowWidthTexels) || component.m_ShadowWidthTexels < 0.0f)
        {
            return GroomSceneShadowComponent{}.m_ShadowWidthTexels;
        }
        return std::min(component.m_ShadowWidthTexels, 16.0f);
    }

    /// The authored fields as GroomLod wants them. The ONE place the component
    /// becomes policy input, so the renderer, a test and the editor cannot each
    /// interpret the fields slightly differently — the same reason
    /// MakeGroomCoatLodPolicy exists, and the same boundary: OLO_SERIALIZE
    /// guards scene YAML and the deserialisers but NOT a direct MCP or native
    /// write, and this helper is what those cross on the way to a comparison
    /// that a NaN would make false in both directions.
    [[nodiscard]] inline GroomLodPolicy MakeGroomLodPolicy(const GroomLodComponent& component) noexcept
    {
        GroomLodPolicy policy;
        policy.Enabled = component.m_Enabled;
        policy.CardPixelSize = component.m_CardPixelSize;
        policy.MeshPixelSize = component.m_MeshPixelSize;
        policy.Hysteresis = component.m_Hysteresis;
        policy.MaxWidthCompensation = component.m_MaxWidthCompensation;
        policy.HoldFrames = component.m_HoldFrames;
        policy.Visibility = GroomLodBudgetCurve{ component.m_VisibilityFullPixelSize, component.m_VisibilitySteps };
        policy.Simulation = GroomLodBudgetCurve{ component.m_SimulationFullPixelSize, component.m_SimulationSteps };
        policy.Shadow = GroomLodBudgetCurve{ component.m_ShadowFullPixelSize, component.m_ShadowSteps };
        // Through the sanitiser, never raw. It is also what enforces the one
        // ordering invariant (mesh threshold <= card threshold) that every
        // stability argument in GroomLod.h rests on.
        return SanitizeGroomLodPolicy(policy);
    }

    /// The authored fields as the LOD policy wants them. The ONE place the
    /// component becomes policy input, so the renderer, a test and the editor
    /// cannot each interpret the fields slightly differently — the same reason
    /// MakeGroomFibreAuthoring exists.
    [[nodiscard]] inline GroomCoatShadow::CoatLodPolicy MakeGroomCoatLodPolicy(
        const GroomCoatShadowComponent& component) noexcept
    {
        GroomCoatShadow::CoatLodPolicy policy;
        // CLAMPED TO THE COMPONENT'S DOCUMENTED RANGES, not merely made
        // non-zero. OLO_SERIALIZE guards scene YAML and the deserialisers; it
        // does NOT guard a direct MCP or native write, and this helper is the
        // one boundary those writes cross on the way to BuildDensityVolume.
        // Unclamped, an authored m_Resolution of 1024 is accepted there and
        // asks for ~1.07e9 voxels — about 17 GB at 16 bytes each.
        policy.BaseResolution = std::clamp(component.m_Resolution, 8u, 256u);
        policy.MaxLodSteps = std::min(component.m_MaxLodSteps, 6u);
        policy.PixelSizeForLod0 = std::isfinite(component.m_PixelSizeForLod0) && component.m_PixelSizeForLod0 > 0.0f
                                      ? std::clamp(component.m_PixelSizeForLod0, 16.0f, 4096.0f)
                                      : 512.0f;
        // SANITISED HERE, not at the point of use. Scene YAML, a save game and
        // the MCP write path all reach the component directly, and only this
        // function stands between any of them and a resolution floor above the
        // base resolution — which would make every coat fall back for a reason
        // that is true but nobody authored.
        policy.MinResolution = std::clamp(component.m_MinResolution, 4u, std::min(64u, policy.BaseResolution));
        return policy;
    }

    /// The authored march step, sanitised. Same boundary and same reason as
    /// MakeGroomCoatLodPolicy: a direct MCP or native write reaches no
    /// OLO_SERIALIZE clamp, and a NaN here becomes the shader's `stepWorld`.
    /// The shader only rejects `stepWorld <= 0.0`, which a NaN passes — it then
    /// flows through ceil(), clamp() and an integer conversion, where a NaN is
    /// undefined rather than merely wrong.
    [[nodiscard]] inline f32 MakeGroomCoatStepVoxels(const GroomCoatShadowComponent& component) noexcept
    {
        if (!std::isfinite(component.m_StepVoxels) || component.m_StepVoxels <= 0.0f)
        {
            return 3.0f;
        }
        return std::clamp(component.m_StepVoxels, 0.25f, 8.0f);
    }

    /// The authored per-crossing extinction, sanitised at the same boundary.
    ///
    /// The fallback is taken from a DEFAULT-CONSTRUCTED component rather than
    /// written out, because #1360 moved that default 1.0 -> 4.0 and this was one
    /// of two places still restating the old number — a restated default is a
    /// second place to forget.
    [[nodiscard]] inline f32 MakeGroomCoatKappa(const GroomCoatShadowComponent& component) noexcept
    {
        if (!std::isfinite(component.m_Kappa) || component.m_Kappa < 0.0f)
        {
            return GroomCoatShadowComponent{}.m_Kappa;
        }
        return std::min(component.m_Kappa, 16.0f);
    }

    /// The requested mode, validated. A corrupt index renders UNSHADOWED rather
    /// than picking a mode nobody authored — the loud answer, and the one that
    /// leaves #1247's picture on screen.
    [[nodiscard]] inline GroomCoatShadow::CoatShadowMode MakeGroomCoatShadowMode(
        const GroomCoatShadowComponent& component) noexcept
    {
        if (!component.m_Enabled)
        {
            return GroomCoatShadow::CoatShadowMode::None;
        }
        return GroomCoatShadow::IsValidCoatShadowMode(static_cast<i32>(component.m_Mode))
                   ? static_cast<GroomCoatShadow::CoatShadowMode>(component.m_Mode)
                   : GroomCoatShadow::CoatShadowMode::None;
    }

    // ── Coat authoring (issue #1251) ─────────────────────────────
    //
    // Bounded, per-entity edits on top of the coat the GROOM ASSET was authored
    // with. The asset carries the roles, densities, lengths, widths, clumps and
    // tints of its groups (GroomCoat.h, cooked as section 9); this component is
    // the runtime lever over them, and is what criterion 3's "bounded runtime
    // parameter edits" means in the editor.
    //
    // A SEPARATE COMPONENT, NOT FIELDS ON GroomComponent, for the reasons
    // GroomBindingComponent gives at length and one of its own: GroomComponent's
    // layout is PINNED at 48 bytes with a whole-object memcmp, and a coat is
    // useful on exactly the grooms that have coat groups — a component that is
    // always present but usually inert is a component whose absence means
    // nothing.
    //
    // EVERY FIELD DEFAULTS TO IDENTITY, so adding this component with defaults
    // renders the coat the asset describes and nothing else. That is not
    // politeness: it is what makes "remove the component" the A/B control for
    // every capture in this feature's evidence, and what keeps a scene authored
    // before #1251 unchanged when the component is added by a tool.
    //
    // Not annotated OLO_PROPERTY and not registered with Lua, the same decision
    // GroomComponent and GroomBindingComponent made and for the same reason:
    // which coat an animal wears is authoring state, and a script that wants a
    // different one wants a different entity. Stated as a decision rather than
    // left as an omission.
    struct GroomCoatComponent
    {
        // Members ordered 8-byte, 4-byte, 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// RGB at the strand's ROOT UV: R scales length, G scales density, B
        /// scales clump. This is criterion 2's "regional map" — muzzle, ears,
        /// body and tail painted in the pelt's own UV space. Zero means no map,
        /// which is all three at 1.
        ///
        /// Sampled per STRAND on the CPU at build time, not per fragment: two of
        /// the three channels decide whether a strand exists and how long it is,
        /// and neither is a question a fragment shader can answer. See
        /// GroomRegionMap.
        AssetHandle m_RegionMap = 0;

        /// RGB at the root UV, multiplied into the strand's tint — criterion 2's
        /// "root UV colour pattern". Zero means no map.
        AssetHandle m_ColorMap = 0;

        // ── The two roles criterion 1 names, adjustable independently ──
        //
        // Multipliers on the group's AUTHORED value, not replacements: an
        // undercoat density of 0.5 halves whatever the groom was groomed with,
        // so one slider means the same thing on every animal. The upper bounds
        // are above 1 on purpose — an artist tuning a reference needs to be able
        // to push past the authored value to see what it is doing.

        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_UndercoatDensity = 1.0f;
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 8.0f)
        f32 m_UndercoatLength = 1.0f;
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 8.0f)
        f32 m_UndercoatWidth = 1.0f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_UndercoatClump = 1.0f;

        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_GuardDensity = 1.0f;
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 8.0f)
        f32 m_GuardLength = 1.0f;
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 8.0f)
        f32 m_GuardWidth = 1.0f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 4.0f)
        f32 m_GuardClump = 1.0f;

        // ── Deterministic variation ──────────────────────────────────
        //
        // A fraction of the value, applied SYMMETRICALLY about it from the
        // strand's own hash — so turning variation up does not also make the
        // coat longer. Criterion 2's "deterministic variation avoids visible
        // repetition": the hash is over the curve index, so it has no period at
        // all and nothing to repeat.

        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_LengthJitter = 0.0f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_WidthJitter = 0.0f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_ShadeJitter = 0.0f;

        /// The root-UV cell edge a clump forms over. Small enough and every
        /// strand is its own clump; large enough and the whole animal is one
        /// tuft. The bounds are GroomCoatLimits' and are restated here because
        /// this annotation is what guards scene YAML.
        OLO_SERIALIZE(Clamp, Min = 0.000244f, Max = 0.25f)
        f32 m_ClumpCellSize = 0.03f;

        /// Salts every per-strand hash. Two animals sharing one groom asset and
        /// one set of parameters are identical without it — which is exactly the
        /// "visible repetition" criterion 2 forbids, appearing between two
        /// instances rather than within one.
        u32 m_VariationSeed = 0;

        /// Bit per GroomCoatRole (Unassigned, Undercoat, GuardHair, Whisker,
        /// LongHair). A clear bit removes that role's strands from the build
        /// entirely — this is criterion 3's "group visibility", and it is a
        /// build-time removal rather than a shader discard so a hidden layer
        /// costs no geometry and no budget.
        ///
        /// CLAMP, not Reject: unlike a mode index every bit pattern in range is
        /// meaningful, and the bits above the last role mean nothing at all, so
        /// saturating a corrupt value to "all roles visible" is the honest
        /// answer rather than a different valid mode.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 31)
        u32 m_RoleVisibilityMask = 31;

        /// Apply any of this at all. Off builds the coat exactly as the cook
        /// produced it, which is the pre-#1251 picture.
        bool m_Enabled = true;

        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u8 Pad1 = 0;
        OLO_SERIALIZE(Skip)
        u8 Pad2 = 0;
        OLO_SERIALIZE(Skip)
        u32 Pad3 = 0;

        GroomCoatComponent() = default;
        GroomCoatComponent(const GroomCoatComponent&) = default;
        GroomCoatComponent& operator=(const GroomCoatComponent&) = default;
        GroomCoatComponent(GroomCoatComponent&&) noexcept = default;
        GroomCoatComponent& operator=(GroomCoatComponent&&) noexcept = default;

        auto operator==(const GroomCoatComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomCoatComponent) == 80,
                  "GroomCoatComponent must have no padding: see BitwiseEqualLayoutTest");

    /// The authored fields as the strand build wants them.
    ///
    /// THE ONE PLACE this component becomes renderer input, so scene YAML, a
    /// save game, an MCP write and a native write cannot each interpret it
    /// slightly differently — the same boundary MakeGroomCoatLodPolicy is, and
    /// the same reason: OLO_SERIALIZE guards the deserialisers and guards
    /// nothing else, and these values reach a hash draw, a multiply against
    /// strand geometry and a cast to an integer.
    ///
    /// The two MAPS are not resolved here: this header may not reach the asset
    /// manager, and the caller (Scene) is the only place that holds both the
    /// component and a resolved map. It fills them in afterwards.
    [[nodiscard]] inline GroomCoatSettings MakeGroomCoatSettings(const GroomCoatComponent& component) noexcept
    {
        // A helper rather than eleven repeated expressions. `fallback` is
        // returned for a non-finite value, which must be tested BEFORE the
        // clamp: std::clamp(NaN, lo, hi) is NaN, so a clamp alone lets one
        // through to a multiply against every vertex of the coat.
        const auto sane = [](f32 value, f32 lo, f32 hi, f32 fallback)
        {
            return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
        };

        GroomCoatSettings settings;
        settings.Enabled = component.m_Enabled;
        // The bits above the last role are meaningless; masking them off here
        // means IsRoleVisible never has to wonder about them.
        settings.RoleVisibilityMask = component.m_RoleVisibilityMask & ((1u << GroomCoatRoleCount) - 1u);

        settings.Undercoat.Density = sane(component.m_UndercoatDensity, 0.0f, 4.0f, 1.0f);
        settings.Undercoat.Length = sane(component.m_UndercoatLength, 0.05f, 8.0f, 1.0f);
        settings.Undercoat.Width = sane(component.m_UndercoatWidth, 0.05f, 8.0f, 1.0f);
        settings.Undercoat.Clump = sane(component.m_UndercoatClump, 0.0f, 4.0f, 1.0f);

        settings.Guard.Density = sane(component.m_GuardDensity, 0.0f, 4.0f, 1.0f);
        settings.Guard.Length = sane(component.m_GuardLength, 0.05f, 8.0f, 1.0f);
        settings.Guard.Width = sane(component.m_GuardWidth, 0.05f, 8.0f, 1.0f);
        settings.Guard.Clump = sane(component.m_GuardClump, 0.0f, 4.0f, 1.0f);

        settings.LengthJitter = sane(component.m_LengthJitter, 0.0f, GroomCoatLimits::MaxJitter, 0.0f);
        settings.WidthJitter = sane(component.m_WidthJitter, 0.0f, GroomCoatLimits::MaxJitter, 0.0f);
        settings.ShadeJitter = sane(component.m_ShadeJitter, 0.0f, GroomCoatLimits::MaxJitter, 0.0f);
        settings.ClumpCellSize = sane(component.m_ClumpCellSize, GroomCoatLimits::MinClumpCellSize,
                                      GroomCoatLimits::MaxClumpCellSize, 0.03f);
        settings.Seed = component.m_VariationSeed;
        return settings;
    }

    // == Groom guide simulation and body collision (issue #1250) ==
    //
    // Moves a coat. A GroomComponent alone renders the shape the groom was
    // cooked with; a GroomBindingComponent (#1249) carries that shape on a
    // deforming body; this adds INERTIA and BODY COLLISION on top of both, by
    // simulating the groom's guide curves and interpolating the rendered coat
    // from them (Groom/GroomGuideSimulation.h, Groom/GroomGuideInfluence.h).
    //
    // A SEPARATE COMPONENT, for the three reasons GroomBindingComponent lists
    // and one more that is specific to this: simulation is the only groom
    // feature whose cost is paid every frame whether or not the camera moves,
    // so its ABSENCE has to mean "this coat is free", and a component that is
    // always present but usually inert cannot say that.
    //
    // Runtime state -- the particles, the accumulator, the fitted body proxy --
    // lives in Scene keyed by UUID, NOT here, exactly as the binding's does:
    // it is per-frame working data, and keeping it out is what lets this stay
    // trivially copyable, hole-free and automatically serialized.
    //
    // Not annotated OLO_PROPERTY and deliberately NOT registered in
    // LuaScriptGlue, the same decision GroomComponent and GroomBindingComponent
    // made. What a coat is groomed and simulated like is authoring state; a
    // script that wants a different coat wants a different entity. The one thing
    // a script would legitimately want -- "reset this coat now" -- is
    // m_ResetKey, which is a plain u32 and needs no glue to be useful from a
    // save game, an MCP write or the inspector. Stated as a decision rather than
    // left as an omission, because the next reader's question is "was this
    // forgotten?".
    struct GroomSimulationComponent
    {
        // Members ordered 8-byte, 4-byte, 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// WORLD-space acceleration on every guide particle. Authored rather
        /// than taken from the physics scene: a coat is a look, it is routinely
        /// tuned away from 9.81 to make fur read at a given scale, and reaching
        /// into JoltScene from here would make a groom's appearance depend on
        /// whether the scene has a physics world at all.
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        glm::vec3 m_Gravity{ 0.0f, -9.81f, 0.0f };

        /// Acceleration back toward the GROOMED rest shape, per unit of offset.
        /// This is the difference between fur and hair: high holds the groom and
        /// only trembles, zero hangs off the body like wet rope.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 2000.0f)
        f32 m_Stiffness = 90.0f;

        /// Velocity damping rate, 1/s.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 60.0f)
        f32 m_Damping = 6.0f;

        /// How much of the momentum the length projection removes is handed
        /// back. Zero degenerates DynamicFollowTheLeader into FollowTheLeader,
        /// which is why the two are one code path; one rings.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_VelocityCorrection = 0.85f;

        /// The fixed step, in Hz. The coat is integrated at THIS rate whatever
        /// the frame rate is, which is the whole of criterion 1's "across
        /// variable frame rate" -- see GroomGuideSimulation.h.
        OLO_SERIALIZE(Clamp, Min = 15.0f, Max = 480.0f)
        f32 m_FixedHz = 60.0f;

        /// The DECLARED length tolerance, as a fraction of rest length. A
        /// contract, not a quality slider: the stats report the measured worst
        /// case against it and GroomGuideSimulationTest fails when the
        /// measurement exceeds it.
        OLO_SERIALIZE(Clamp, Min = 0.0001f, Max = 0.5f)
        f32 m_StretchTolerance = 0.01f;

        /// World-space distance the BODY may move in one frame before the frame
        /// is a cut rather than motion. On a cut the coat is re-seeded at its
        /// groomed shape -- it must not be dragged across the level by its own
        /// length constraint.
        OLO_SERIALIZE(Clamp, Min = 0.001f, Max = 1000000.0f)
        f32 m_TeleportDistance = 1.0f;

        /// Multiplies every fitted capsule's radius. The authoring lever that
        /// stands in for a hand-placed proxy rig -- see GroomBodyCollider.h.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_ColliderRadiusScale = 1.0f;

        /// World-space shell a strand is additionally held off the body by. The
        /// solver enforces length AFTER penetration, so this is what buys back
        /// the fraction of a segment a particle may end a step inside the proxy.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_ColliderPadding = 0.0f;

        /// Tangential velocity retained on contact. 0 is fur sticking to skin,
        /// 1 is frictionless slide.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_ColliderFriction = 0.35f;

        /// The catch-up bound. Arrears past MaxSubsteps * (1/FixedHz) are
        /// DROPPED and reported, never integrated.
        OLO_SERIALIZE(Clamp, Min = 1, Max = 8)
        u32 m_MaxSubsteps = 4;

        /// PositionBasedDistance only.
        OLO_SERIALIZE(Clamp, Min = 1, Max = 16)
        u32 m_Iterations = 4;

        // == Per-group simulation budgets (criterion 4) ==
        //
        // PER ROLE, not per group id, and five named fields rather than an
        // array. Per role because that is how the coat is already authored
        // (GroomCoat.h assigns every group a role, and every other per-group
        // budget in this subsystem is spent per role); named fields because no
        // component in this engine has an array member and the generated scene
        // YAML, save-game and MCP field registry all read a named field with no
        // special case.
        //
        // The budget is a STRIDE over the role's guides, never the first N --
        // the same rule the strand budget follows, and for the same reason:
        // taking the first N takes one end of the pelt and leaves the other side
        // of the animal unsimulated, which reads as a broken binding.
        //
        // Whiskers default LOW and guard hair HIGH on purpose. There are a dozen
        // whiskers and they are individually readable, so they need no
        // decimation; guard hair makes the silhouette, which is the thing motion
        // is actually seen in.

        OLO_SERIALIZE(Clamp, Min = 0, Max = 65536)
        u32 m_MaxGuidesUnassigned = 256;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 65536)
        u32 m_MaxGuidesUndercoat = 128;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 65536)
        u32 m_MaxGuidesGuardHair = 512;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 65536)
        u32 m_MaxGuidesWhisker = 64;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 65536)
        u32 m_MaxGuidesLongHair = 512;

        /// The RESET CONTROL (criterion 4). Bump it -- from the inspector, a
        /// script, a save game or an MCP write -- and the next frame re-seeds
        /// the coat at its groomed shape and emits zero motion.
        ///
        /// A COUNTER, not a bool the scene clears. A bool would make the reset a
        /// mutation of a component the tick is meant to read, it would be lost
        /// on a save/load between the set and the consume, and two systems
        /// asking for a reset on one frame would race to clear it. Comparing
        /// against a stored copy has none of those problems and costs one u32.
        u32 m_ResetKey = 0;

        /// GroomSolverModel. Stored as a u8 rather than as the enum so the
        /// component keeps its pinned, hole-free, trivially-copyable layout.
        ///
        /// REJECT, not Clamp: this is a discriminated model index, so saturating
        /// turns a corrupt value into a DIFFERENT valid solver -- the case
        /// ComponentReflection.h names, and the case GroomComponent's
        /// m_CompositionMode was already bitten by.
        OLO_SERIALIZE(Reject, Min = 0, Max = 2)
        u8 m_Model = static_cast<u8>(GroomSolverModel::DynamicFollowTheLeader);

        /// GroomSimulationDebugView. Reject for the same reason.
        OLO_SERIALIZE(Reject, Min = 0, Max = 3)
        u8 m_DebugView = static_cast<u8>(GroomSimulationDebugView::None);

        /// Simulate at all. Off draws exactly the coat #1251 drew, which is what
        /// makes every capture those issues committed still mean what it meant.
        bool m_Enabled = true;

        /// Collide against the fitted body proxy. Off is a coat with inertia and
        /// no body, which is a legitimate authoring choice for a short pelt that
        /// never leaves the surface and a useful A/B when diagnosing a proxy.
        bool m_Collide = true;

        GroomSimulationComponent() = default;
        GroomSimulationComponent(const GroomSimulationComponent&) = default;
        GroomSimulationComponent& operator=(const GroomSimulationComponent&) = default;
        GroomSimulationComponent(GroomSimulationComponent&&) noexcept = default;
        GroomSimulationComponent& operator=(GroomSimulationComponent&&) noexcept = default;

        auto operator==(const GroomSimulationComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(GroomSimulationComponent) == 84,
                  "GroomSimulationComponent must have no padding: see BitwiseEqualLayoutTest");

    // Something that pushes a coat aside (issue #1559): the hand petting a dog,
    // a toy in its mouth. A sphere -- or a capsule along the entity's local Y
    // when m_HalfHeight > 0 -- carried by the entity's COMPOSED world transform,
    // so it can ride a bone.
    //
    // Every simulated coat whose guides it reaches is pushed out of it to its
    // FULL radius. That is the difference from the fitted body proxy, which
    // holds fur only as far out as the groom placed it (the groom's own short
    // fur lies inside the proxy): a body capsule must not lift the coat, a hand
    // must part it. Up to GroomSimulationLimits::MaxExternalColliders reach one
    // coat, nearest first, and only a coat whose GroomSimulationComponent::
    // m_Collide is on. The strands follow their guides' displacement, so the
    // parting is as fine as the coat's guide density.
    struct GroomColliderComponent
    {
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.001f, Max = 10.0f)
        f32 m_Radius = 0.05f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_HalfHeight = 0.0f;
        OLO_PROPERTY()
        bool m_Enabled = true;

        auto operator==(const GroomColliderComponent&) const -> bool = default;
    };

    // Pick volumes on a skinned character (issue #1559): one capsule per bone,
    // fitted to that bone's own skin vertices at rest -- the fit the groom's body
    // proxy uses (GroomBodyCollider.h) -- and carried by this frame's bone
    // palette, choose which bones' skin a ray is tested against; the hit is on
    // that skin, posed. A ray picks the ANIMATED body (Scene::RaycastPickVolumes)
    // with no physics body to fight the animation and nothing to author per
    // character.
    //
    // m_Regions names groups of bones so gameplay can ask "where" rather than
    // "which bone": `Name: bone, bone; Name: bone` -- regions separated by ';',
    // a region's bones by ','. A bone in no region answers with its own name.
    // m_Padding widens every capsule, in world units, so a capsule fitted inside
    // a limb still reaches the skin it stands for; m_RadiusScale scales the
    // fitted radius. Neither moves the hit, which is on the skin.
    struct PickVolumesComponent
    {
        std::string m_Regions;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_Padding = 0.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_RadiusScale = 1.0f;
        OLO_PROPERTY()
        bool m_Enabled = true;

        auto operator==(const PickVolumesComponent&) const -> bool = default;
    };

    /// The authored fields as the solver wants them.
    ///
    /// THE ONE PLACE this component becomes solver input, so scene YAML, a save
    /// game, an MCP write and a native write cannot each interpret it slightly
    /// differently -- the same boundary MakeGroomCoatSettings is, and the same
    /// reason: OLO_SERIALIZE guards the deserialisers and guards nothing else,
    /// and these values reach an integrator that runs sixty times a second.
    [[nodiscard]] inline GroomSimulationParams MakeGroomSimulationParams(
        const GroomSimulationComponent& component) noexcept
    {
        // Finiteness BEFORE the clamp: std::clamp(NaN, lo, hi) is NaN, so a
        // clamp alone lets one through to the integrator, and one NaN particle
        // poisons every strand that interpolates from its guide.
        const auto sane = [](f32 value, f32 lo, f32 hi, f32 fallback)
        { return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback; };

        GroomSimulationParams params;
        params.Gravity =
            Math::IsFinite(component.m_Gravity) ? component.m_Gravity : glm::vec3(0.0f, -9.81f, 0.0f);
        params.Stiffness = sane(component.m_Stiffness, GroomSimulationLimits::MinStiffness,
                                GroomSimulationLimits::MaxStiffness, 90.0f);
        params.Damping = sane(component.m_Damping, GroomSimulationLimits::MinDamping,
                              GroomSimulationLimits::MaxDamping, 6.0f);
        params.VelocityCorrection =
            sane(component.m_VelocityCorrection, GroomSimulationLimits::MinVelocityCorrection,
                 GroomSimulationLimits::MaxVelocityCorrection, 0.85f);
        params.FixedHz = sane(component.m_FixedHz, GroomSimulationLimits::MinFixedHz,
                              GroomSimulationLimits::MaxFixedHz, 60.0f);
        params.StretchTolerance =
            sane(component.m_StretchTolerance, GroomSimulationLimits::MinStretchTolerance,
                 GroomSimulationLimits::MaxStretchTolerance, GroomSimulationLimits::DefaultStretchTolerance);
        params.ColliderPadding = sane(component.m_ColliderPadding, 0.0f, GroomSimulationLimits::MaxPadding, 0.0f);
        params.ColliderFriction = sane(component.m_ColliderFriction, GroomSimulationLimits::MinFriction,
                                       GroomSimulationLimits::MaxFriction, 0.35f);
        params.MaxSubsteps = std::clamp(component.m_MaxSubsteps, GroomSimulationLimits::MinSubsteps,
                                        GroomSimulationLimits::MaxSubsteps);
        params.Iterations = std::clamp(component.m_Iterations, GroomSimulationLimits::MinIterations,
                                       GroomSimulationLimits::MaxIterations);
        // REJECT to the default. Saturating a corrupt index would select a
        // different VALID solver, which is a coat that is silently simulated by
        // something nobody chose.
        params.Model = IsValidGroomSolverModel(static_cast<i32>(component.m_Model))
                           ? static_cast<GroomSolverModel>(component.m_Model)
                           : GroomSolverModel::DynamicFollowTheLeader;
        params.CollisionEnabled = component.m_Collide;
        return params;
    }

    /// The guide budget this component authorises for `role`.
    ///
    /// A function rather than five reads at the call site, so the mapping from
    /// role to field exists exactly once and a role added to GroomCoatRole later
    /// fails to compile here rather than silently taking the Unassigned budget
    /// everywhere.
    /// The authored collider radius scale, sanitised.
    ///
    /// Separate from MakeGroomSimulationParams because it is consumed at a
    /// different place: ResolveGroomBodyColliders bakes it into the world-space
    /// capsule, and the solver then sees a capsule that is already the right
    /// size. One application, one place -- see GroomSimulationParams.
    [[nodiscard]] inline f32 MakeGroomColliderRadiusScale(const GroomSimulationComponent& component) noexcept
    {
        return std::isfinite(component.m_ColliderRadiusScale)
                   ? std::clamp(component.m_ColliderRadiusScale, GroomSimulationLimits::MinRadiusScale,
                                GroomSimulationLimits::MaxRadiusScale)
                   : 1.0f;
    }

    [[nodiscard]] inline u32 GroomGuideBudgetForRole(const GroomSimulationComponent& component,
                                                     GroomCoatRole role) noexcept
    {
        switch (role)
        {
            case GroomCoatRole::Unassigned:
                return component.m_MaxGuidesUnassigned;
            case GroomCoatRole::Undercoat:
                return component.m_MaxGuidesUndercoat;
            case GroomCoatRole::GuardHair:
                return component.m_MaxGuidesGuardHair;
            case GroomCoatRole::Whisker:
                return component.m_MaxGuidesWhisker;
            case GroomCoatRole::LongHair:
                return component.m_MaxGuidesLongHair;
            case GroomCoatRole::Count:
                break;
        }
        return 0u;
    }

    // ── Multi-animal scheduling and budgets (issue #1258) ────────────────
    //
    // NEITHER IS REGISTERED WITH LUA, and that is a decision rather than an
    // omission. It matches GroomComponent, GroomLodComponent and
    // GroomSimulationComponent, and for their reason: these are RENDERER BUDGET
    // surfaces whose fields are consumed once per frame by the scheduler, and a
    // script writing one mid-tick would change an allocation the frame has
    // already partly spent — the half-budgeted frame being exactly the state
    // the hysteresis and the hold exist to prevent. A script that wants to
    // promote an animal should do it through a role change at a scene seam, and
    // when something needs that, it is one registration in
    // LuaScriptGlue.cpp::RegisterAllTypes rather than a redesign.
    //
    // TWO COMPONENTS AND NOT ONE, and the split is the feature rather than a
    // filing choice. AnimalBudgetComponent says what an animal is WORTH, which
    // is a rendering decision that has to survive the animal standing still.
    // AnimalPathComponent says where it GOES, which is a population decision
    // that has to reproduce bit for bit. A hero usually has the first and not
    // the second; a background animal has both; and merging them would make
    // "give this animal a role" imply "and also move it", which is how a
    // hand-placed hero ends up on a circle.

    /// What an animal is worth to the frame, and how far its work may be cut.
    ///
    /// The presence of this component is what makes an entity a candidate for
    /// the population budget at all. An animated, groomed entity WITHOUT one is
    /// scheduled exactly as #1252 left it — its own distance ladder, no
    /// arbitration — so nothing authored before this feature changes.
    struct AnimalBudgetComponent
    {
        // Members ordered 4-byte then 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// How far this animal's FASTEST BONE travels, in metres, during one
        /// full-rate frame at 60 Hz.
        ///
        /// AUTHORED RATHER THAN MEASURED, and that is deliberate twice over.
        /// Measuring it needs the pose evaluated, which is the very work the
        /// deformation budget exists to skip — so a measured value would be
        /// available only for animals that were not being budgeted. And it is a
        /// property of the CLIP SET rather than of the frame: a sprint cycle is
        /// the bound whether or not the animal is sprinting right now, and
        /// budgeting on the current gait would let an animal that happened to
        /// be idle earn a tick rate it cannot keep when it starts to run.
        ///
        /// The scheduler projects this to pixels and derives the coarsest
        /// deformation step that keeps a single pose update under
        /// RendererSettings::AnimalMaxPoseStepPixels. Zero means "never moves",
        /// which lets the rate drop as far as the caps allow.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_FullRateMotionMetres = 0.05f;

        /// Halvings each axis may take for THIS animal, on top of whatever the
        /// population budget and the floors allow. Four numbers rather than
        /// one, for GroomLodComponent's reason: the axes degrade differently
        /// and are noticed differently, so an author who will accept a coarse
        /// coat on a distant yak but not a coarse gait must be able to say so.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 16)
        u32 m_MaxDeformationSteps = 3;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 16)
        u32 m_MaxSimulationSteps = 4;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 16)
        u32 m_MaxVisibilitySteps = 4;
        OLO_SERIALIZE(Clamp, Min = 0, Max = 16)
        u32 m_MaxShadowSteps = 3;

        /// What this animal is FOR, as an AnimalRole. Hero is protected: while
        /// RendererSettings::AnimalProtectHero is set it is never coarsened at
        /// all, and a population that cannot be served with the hero at full
        /// rate is REPORTED rather than absorbed by quietly degrading it.
        ///
        /// A u8 rather than the enum so the generated serialisers and the MCP
        /// field registry see a plain integer, matching
        /// GroomComponent::m_CompositionMode. Read it through MakeAnimalRole,
        /// never by a raw cast.
        OLO_SERIALIZE(Clamp, Min = 0, Max = 2)
        u8 m_Role = 2; // AnimalRole::Background

        /// False removes this animal from the population budget entirely: it
        /// then runs at whatever its own ladders ask for, which is the
        /// pre-#1258 frame. The per-entity half of the A/B control.
        bool m_Enabled = true;

        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u8 Pad1 = 0;

        AnimalBudgetComponent() = default;
        AnimalBudgetComponent(const AnimalBudgetComponent&) = default;
        AnimalBudgetComponent& operator=(const AnimalBudgetComponent&) = default;
        AnimalBudgetComponent(AnimalBudgetComponent&&) noexcept = default;
        AnimalBudgetComponent& operator=(AnimalBudgetComponent&&) noexcept = default;

        auto operator==(const AnimalBudgetComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(AnimalBudgetComponent) == 24,
                  "AnimalBudgetComponent must have no padding: see BitwiseEqualLayoutTest");

    /// The component's role, validated. The ONE place the stored integer
    /// becomes an AnimalRole, so a corrupt scene, a save game and an MCP write
    /// cannot each be interpreted slightly differently — MakeGroomLodPolicy's
    /// boundary and its reason: OLO_SERIALIZE guards scene YAML and the
    /// deserialisers but NOT a direct native or MCP write.
    ///
    /// An out-of-range value takes Background rather than Hero. The safe
    /// default for a broken number is the animal that gives way, not the one
    /// that is protected: a scene full of accidental heroes would make the
    /// budget unservable and report BudgetExceeded forever.
    [[nodiscard]] inline AnimalRole MakeAnimalRole(const AnimalBudgetComponent& component) noexcept
    {
        return IsValidAnimalRole(static_cast<i32>(component.m_Role)) ? static_cast<AnimalRole>(component.m_Role)
                                                                     : AnimalRole::Background;
    }

    /// The per-animal step caps as the scheduler wants them, in axis order.
    [[nodiscard]] inline std::array<u32, AnimalWorkAxisCount> MakeAnimalMaxSteps(
        const AnimalBudgetComponent& component) noexcept
    {
        std::array<u32, AnimalWorkAxisCount> steps{};
        steps[static_cast<sizet>(AnimalWorkAxis::Deformation)] = component.m_MaxDeformationSteps;
        steps[static_cast<sizet>(AnimalWorkAxis::Simulation)] = component.m_MaxSimulationSteps;
        steps[static_cast<sizet>(AnimalWorkAxis::Visibility)] = component.m_MaxVisibilitySteps;
        steps[static_cast<sizet>(AnimalWorkAxis::Shadow)] = component.m_MaxShadowSteps;
        return steps;
    }

    /// A seeded, closed-form trajectory — the reproducible half of criterion 1.
    ///
    /// CLOSED FORM IN THE FRAME INDEX, NEVER AN ACCUMULATION, and that is the
    /// whole reason this exists rather than a script or a physics body. An
    /// accumulated path drifts with the frame rate, so the same scene captured
    /// at a different dt puts the animals somewhere else and every measurement
    /// downstream is comparing two different populations. The position at time
    /// t is a pure function of the authored figure and t, exactly as
    /// BenchmarkManifest::CameraPoseAtFrame is — and for the same reason: the
    /// test binary steps a mock clock while the editor counts live frames, and
    /// the two have to trace the same path without drifting apart.
    ///
    /// The path is a LISSAJOUS FIGURE rather than a circle. A herd on circles
    /// keeps every animal at a constant distance from the camera, so the
    /// distance ladders never move and the budget is never exercised — the
    /// population would look busy and measure nothing.
    struct AnimalPathComponent
    {
        // Members ordered 4-byte then 1-byte so the layout has no alignment
        // holes (issue #1019): operator== below is a whole-object memcmp.

        /// Metres. The two half-axes of the figure.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10000.0f)
        f32 m_RadiusX = 12.0f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10000.0f)
        f32 m_RadiusZ = 8.0f;

        /// Radians per second on each axis. Their RATIO is what makes the
        /// figure close or not; unequal ratios keep the population from
        /// re-synchronising into a line, which is what a herd on one frequency
        /// does after a few laps.
        OLO_SERIALIZE(Clamp, Min = -100.0f, Max = 100.0f)
        f32 m_RateX = 0.35f;
        OLO_SERIALIZE(Clamp, Min = -100.0f, Max = 100.0f)
        f32 m_RateZ = 0.52f;

        /// Radians. The per-animal offset that makes a herd a herd rather than
        /// one animal drawn N times. Written by the scene generator from the
        /// population seed, so a regenerated scene reproduces exactly.
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        f32 m_PhaseX = 0.0f;
        OLO_SERIALIZE(Clamp, Min = -1000.0f, Max = 1000.0f)
        f32 m_PhaseZ = 0.0f;

        /// The centre the figure is traced around, in world metres. Captured
        /// from the entity's authored translation on first tick when
        /// m_HasOrigin is false, so an artist can place a herd by dragging it.
        OLO_SERIALIZE(Clamp, Min = -1000000.0f, Max = 1000000.0f)
        f32 m_OriginX = 0.0f;
        OLO_SERIALIZE(Clamp, Min = -1000000.0f, Max = 1000000.0f)
        f32 m_OriginY = 0.0f;
        OLO_SERIALIZE(Clamp, Min = -1000000.0f, Max = 1000000.0f)
        f32 m_OriginZ = 0.0f;

        /// Seconds elapsed on this path. ADVANCED BY THE FIXED TICK and stored
        /// so a save game resumes where it paused, but never used as an
        /// accumulator for the POSITION — the position is computed from it in
        /// closed form, so a dropped or doubled frame moves the animal to where
        /// that time says rather than compounding an error.
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000000000.0f)
        f32 m_ElapsedSeconds = 0.0f;

        /// True once m_Origin* has been captured from the authored transform.
        /// A flag and not a sentinel origin, because (0,0,0) is a perfectly
        /// ordinary place to put a herd.
        bool m_HasOrigin = false;

        /// Whether the animal faces along its own velocity. Off leaves the
        /// authored rotation alone, which is what a hero being posed by hand
        /// wants.
        ///
        /// NOT NAMED `m_OrientToPath`, and the reason is a test rather than a
        /// preference: AssetContentValidity treats any scene-YAML key ENDING IN
        /// "Path" as a file reference and fails the whole suite when it does not
        /// resolve on disk. A bool called OrientToPath serialises to exactly
        /// that and took the asset-validity suite down on CI while building
        /// clean locally.
        bool m_FaceAlongMotion = true;

        /// False freezes the animal at its current position. The control arm
        /// for a capture that needs a still frame of a moving population.
        bool m_Enabled = true;

        /// Stand on the ground under the path (issue #1259): each tick the
        /// animal's height is the terrain surface at its XZ, so a herd crosses
        /// hills instead of floating over them or sinking into them. The
        /// origin's Y is then unused. Where no terrain covers the point the
        /// last height stays, so an animal is never dropped to zero.
        bool m_FollowTerrain = false;

        AnimalPathComponent() = default;
        AnimalPathComponent(const AnimalPathComponent&) = default;
        AnimalPathComponent& operator=(const AnimalPathComponent&) = default;
        AnimalPathComponent(AnimalPathComponent&&) noexcept = default;
        AnimalPathComponent& operator=(AnimalPathComponent&&) noexcept = default;

        auto operator==(const AnimalPathComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(AnimalPathComponent) == 44,
                  "AnimalPathComponent must have no padding: see BitwiseEqualLayoutTest");

    /// Where this path puts the animal at `seconds`, relative to its origin.
    ///
    /// PURE AND CLOSED FORM: no state, no clock, no accumulation. That is what
    /// makes the offset at 2t the same point however many frames were used to
    /// get there, which is criterion 1's "reproducible trajectories" stated as
    /// a property rather than as a hope.
    [[nodiscard]] inline glm::vec3 AnimalPathOffsetAt(const AnimalPathComponent& path, f32 seconds) noexcept
    {
        const f32 t = std::isfinite(seconds) ? seconds : 0.0f;
        const f32 rx = std::isfinite(path.m_RadiusX) ? path.m_RadiusX : 0.0f;
        const f32 rz = std::isfinite(path.m_RadiusZ) ? path.m_RadiusZ : 0.0f;
        const f32 wx = std::isfinite(path.m_RateX) ? path.m_RateX : 0.0f;
        const f32 wz = std::isfinite(path.m_RateZ) ? path.m_RateZ : 0.0f;
        const f32 px = std::isfinite(path.m_PhaseX) ? path.m_PhaseX : 0.0f;
        const f32 pz = std::isfinite(path.m_PhaseZ) ? path.m_PhaseZ : 0.0f;
        return glm::vec3{ rx * std::sin(wx * t + px), 0.0f, rz * std::sin(wz * t + pz) };
    }

    /// The tangent of the path at `seconds` — the analytic derivative, not a
    /// finite difference between two sampled points.
    ///
    /// The derivative and not a difference, because a difference is undefined
    /// at dt == 0 (a paused frame) and noisy at small dt, and this is what the
    /// animal's facing is built from: an orientation that jittered at low speed
    /// would be a visible spin on an animal standing still.
    [[nodiscard]] inline glm::vec3 AnimalPathTangentAt(const AnimalPathComponent& path, f32 seconds) noexcept
    {
        const f32 t = std::isfinite(seconds) ? seconds : 0.0f;
        const f32 rx = std::isfinite(path.m_RadiusX) ? path.m_RadiusX : 0.0f;
        const f32 rz = std::isfinite(path.m_RadiusZ) ? path.m_RadiusZ : 0.0f;
        const f32 wx = std::isfinite(path.m_RateX) ? path.m_RateX : 0.0f;
        const f32 wz = std::isfinite(path.m_RateZ) ? path.m_RateZ : 0.0f;
        const f32 px = std::isfinite(path.m_PhaseX) ? path.m_PhaseX : 0.0f;
        const f32 pz = std::isfinite(path.m_PhaseZ) ? path.m_PhaseZ : 0.0f;
        return glm::vec3{ rx * wx * std::cos(wx * t + px), 0.0f, rz * wz * std::cos(wz * t + pz) };
    }

    // ── GPU Fluid Simulation (Position-Based Fluids, issue #630) ─────────

    enum class FluidSolverMode : i32
    {
        Auto = 0, // GPU when a graphics device exists, CPU otherwise (headless / OloServer)
        GPU = 1,  // GPU solver; demotes to CPU (warn-once) on a device-less process —
                  // authored content cannot force GL calls on OloServer (ADR 0011 (86))
        CPU = 2   // deterministic CPU reference solver (also forced by OLO_FLUID_SEQUENTIAL=1)
    };

    /// A particle-fluid domain. The simulation runs inside an axis-aligned box
    /// centred on the entity's world translation (entity rotation is
    /// deliberately ignored — the solver grid is axis-aligned). Solver tuning
    /// beyond the domain itself comes from the referenced FluidSettings asset.
    struct FluidComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. Seven bytes: the next member is 8-byte aligned.
        // See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;
        OLO_SERIALIZE(Skip)
        u32 Pad2 = 0;

        AssetHandle m_Settings = 0; // FluidSettings asset; 0 = engine defaults

        OLO_SERIALIZE(Clamp, Min = 0.25f, Max = 256.0f)
        glm::vec3 m_DomainHalfExtents = { 4.0f, 4.0f, 4.0f };

        OLO_SERIALIZE(Clamp, Min = 64, Max = 1000000)
        u32 m_MaxParticles = 65536;

        OLO_SERIALIZE(Clamp, Min = 0, Max = 2)
        FluidSolverMode m_SolverMode = FluidSolverMode::Auto;

        // Fill the lower fraction of the domain with resting fluid when the
        // simulation starts (dam-break / pre-filled pool without an emitter).
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        OLO_PROPERTY()
        f32 m_PrefillFraction = 0.0f;

        FluidComponent() = default;
        FluidComponent(const FluidComponent&) = default;
        FluidComponent& operator=(const FluidComponent&) = default;
        FluidComponent(FluidComponent&&) noexcept = default;
        FluidComponent& operator=(FluidComponent&&) noexcept = default;

        auto operator==(const FluidComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(FluidComponent) == 40, "FluidComponent must have no padding: see BitwiseEqualLayoutTest");

    /// Emits fluid particles into the FluidComponent domain that contains the
    /// emitter's world position. Particles spawn on a disc of m_SpreadRadius
    /// perpendicular to the emitter's forward axis (local -Z, rotated by the
    /// entity's world rotation) with initial speed m_Speed along it.
    struct FluidEmitterComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;

        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 200000.0f)
        OLO_PROPERTY()
        f32 m_Rate = 500.0f; // particles per second

        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        OLO_PROPERTY()
        f32 m_Speed = 4.0f; // initial speed, m/s

        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 10.0f)
        f32 m_SpreadRadius = 0.15f; // spawn-disc radius, metres

        FluidEmitterComponent() = default;
        FluidEmitterComponent(const FluidEmitterComponent&) = default;
        FluidEmitterComponent& operator=(const FluidEmitterComponent&) = default;
        FluidEmitterComponent(FluidEmitterComponent&&) noexcept = default;
        FluidEmitterComponent& operator=(FluidEmitterComponent&&) noexcept = default;

        auto operator==(const FluidEmitterComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(FluidEmitterComponent) == 16, "FluidEmitterComponent must have no padding: see BitwiseEqualLayoutTest");

    /// Deletes fluid particles inside an axis-aligned box centred on the
    /// entity's world translation (drains, level-exit volumes).
    struct FluidKillVolumeComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_SERIALIZE(Skip)
        u16 Pad1 = 0;

        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 256.0f)
        glm::vec3 m_HalfExtents = { 1.0f, 1.0f, 1.0f };

        FluidKillVolumeComponent() = default;
        FluidKillVolumeComponent(const FluidKillVolumeComponent&) = default;
        FluidKillVolumeComponent& operator=(const FluidKillVolumeComponent&) = default;
        FluidKillVolumeComponent(FluidKillVolumeComponent&&) noexcept = default;
        FluidKillVolumeComponent& operator=(FluidKillVolumeComponent&&) noexcept = default;

        auto operator==(const FluidKillVolumeComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(FluidKillVolumeComponent) == 16, "FluidKillVolumeComponent must have no padding: see BitwiseEqualLayoutTest");

    // ── Local Fog Volume ─────────────────────────────────────────────────

    enum class FogVolumeShape : i32
    {
        Box = 0,
        Sphere = 1,
        Cylinder = 2,
        // OpenVDB-imported density grid (#724). Samples m_DensityVolume's
        // Texture3D within the entity's [-Extents, Extents] local-space
        // bounds instead of the SDF-based falloff the other shapes use — see
        // VolumetricFogPass.cpp. Only one Texture3D volume renders at a time
        // in this first slice (the highest-priority enabled entity with this
        // shape and a non-zero m_DensityVolume); a documented limitation,
        // not a silent drop — see docs/agent-rules/asset-import-usd-alembic.md's
        // sibling volumetric doc.
        Texture3D = 3,
    };

    struct FogVolumeComponent
    {
        // Shape & spatial parameters
        OLO_SERIALIZE(Clamp, Min = 0, Max = 3)
        FogVolumeShape m_Shape = FogVolumeShape::Box;
        // Half-extents for Box/Cylinder, radius for Sphere uses x, half-extents
        // of the sampled volume for Texture3D. Floored well above 0: Box/
        // Sphere/Cylinder's SDFs tolerate a zero extent harmlessly, but the
        // Texture3D branch (FogVolumeCommon.glsl) divides local position by
        // this to build sampling UVW — a zero/near-zero axis there produces a
        // NaN/Inf the shader's own bounds check cannot catch (see the comment
        // at evaluateFogVolumesAtPointVDB's `max(extents, vec3(0.01))` floor,
        // which is the second, always-on line of defence).
        OLO_SERIALIZE(Clamp, Min = 0.05f, Max = 1000.0f)
        glm::vec3 m_Extents = { 5.0f, 5.0f, 5.0f };

        // Fog parameters
        glm::vec3 m_Color = { 0.6f, 0.65f, 0.7f };
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_Density = 0.5f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_FalloffDistance = 1.0f; // Boundary fade distance (world-space)
        OLO_SERIALIZE(Clamp, Min = -100, Max = 100)
        i32 m_Priority = 0; // Sorting priority for overlapping volumes
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_BlendWeight = 1.0f; // 0-1 blend strength

        // Flags. Declared before the 8-byte asset handle so the layout has no
        // alignment holes (issue #1019): operator== below is a whole-object memcmp.
        bool m_Enabled = true;
        bool m_AffectTransparent = false; // Whether to affect transparent objects
        OLO_SERIALIZE(Skip)
        u16 Pad0 = 0;

        // OpenVDB-imported volume asset (#724, Volume asset type). Only used
        // when m_Shape == FogVolumeShape::Texture3D; 0 = none (renders
        // nothing for this volume even if the shape is set).
        AssetHandle m_DensityVolume = 0;

        FogVolumeComponent() = default;
        FogVolumeComponent(const FogVolumeComponent&) = default;
        FogVolumeComponent& operator=(const FogVolumeComponent&) = default;
        FogVolumeComponent(FogVolumeComponent&&) noexcept = default;
        FogVolumeComponent& operator=(FogVolumeComponent&&) noexcept = default;

        auto operator==(const FogVolumeComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(FogVolumeComponent) == 56, "FogVolumeComponent must have no padding: see BitwiseEqualLayoutTest");

    // ── Deferred Decal ───────────────────────────────────────────────────

    // Which G-Buffer channel(s) a decal overrides. In Deferred mode each mode
    // selects a different shader variant + draw-buffer mask so the renderer
    // can layer projected albedo, normal, and roughness/metallic/AO decals
    // over the same surface without touching unrelated G-Buffer slots.
    enum class DecalMode : u8
    {
        Albedo = 0,
        Normal = 1,
        RMA = 2,      // Roughness / Metallic / AO
        Emissive = 3, // HDR emissive into RT2 (deferred bloom-capable)
    };

    struct DecalComponent
    {
        OLO_SERIALIZE(TextureSRGB)
        Ref<Texture2D> m_AlbedoTexture = nullptr;
        OLO_SERIALIZE(TextureLinear)
        Ref<Texture2D> m_NormalTexture = nullptr; // Tangent-space normal map (Normal mode)
        OLO_SERIALIZE(TextureLinear)
        Ref<Texture2D> m_RMATexture = nullptr; // R=Roughness, G=Metallic, B=AO (RMA mode)
        OLO_SERIALIZE(TextureSRGB)
        Ref<Texture2D> m_EmissiveTexture = nullptr; // RGB=emissive, A=mask (Emissive mode)
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        glm::vec4 m_Color = { 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec3 m_Size = { 1.0f, 1.0f, 1.0f };
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_FadeDistance = 0.5f;
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1.0f)
        f32 m_NormalAngleThreshold = 0.5f;
        OLO_SERIALIZE(Reject, Min = 0, Max = 3)
        DecalMode m_Mode = DecalMode::Albedo;
        // Force the forward (alpha-blended / WB-OIT) decal path even when
        // the active RenderingPath is Deferred. Opaque deferred decals are
        // baked into the G-Buffer pre-lighting and can't blend against the
        // lit scene; transparent decals bypass the G-Buffer overlay and
        // composite over the lit scene colour in the graph-scheduled
        // DecalRenderPass::Execute that runs after DeferredLightingPass.
        bool m_Transparent = false;
        // A terrain data overlay's class patterns (TerrainDataOverlay.h): the spacing of the
        // marks in pixels of a 1080-line frame. The albedo's alpha then carries a pattern in its
        // low bits, so this is set only by the code that baked such a texture. 0: a plain decal.
        OLO_SERIALIZE(Skip)
        f32 m_ClassPatternPeriod = 0.0f;

        DecalComponent() = default;
        DecalComponent(const DecalComponent&) = default;
        DecalComponent& operator=(const DecalComponent&) = default;
        DecalComponent(DecalComponent&&) noexcept = default;
        DecalComponent& operator=(DecalComponent&&) noexcept = default;

        auto operator==(const DecalComponent& other) const -> bool = default;
    };

    // ── LOD Group ────────────────────────────────────────────────────

    struct LODGroupComponent
    {
        LODGroup m_LODGroup;
        OLO_SERIALIZE(Skip)
        TArray<AssetHandle> m_GeneratedLODHandles; // Transient — excluded from copy & equality
        bool m_Enabled = true;
        // True when the chain came from MeshOptimization::GenerateAutoLODGroup rather
        // than from an author (issue #711). Its levels reference MEMORY-ONLY Mesh
        // assets, whose handles cannot survive a process restart, so the scene
        // serializer treats such a group as DERIVED data: it persists this flag and
        // regenerates the levels on load rather than writing handles nothing can
        // resolve. An authored group is persisted level by level as before.
        //
        // OLO_SERIALIZE(Skip) is here for its OTHER effect: this component's scene
        // (de)serialize is hand-written (kComponentsCustomSerialize), so the tag
        // changes nothing there — but the shared field scan also feeds the MCP
        // writable-field registry, and flipping this flag true from a debug tool
        // would make the next save DROP an authored group's levels. It is a
        // provenance record, not a knob.
        OLO_SERIALIZE(Skip)
        bool m_AutoGenerated = false;

        // The level resolved for this entity's SHARED ANIMATED SURFACE, decided once
        // per frame at the frame boundary by Scene::SelectAnimatedSurfaceLOD (#1227)
        // and then used by BOTH the morph deformation pass and the animated draw
        // loop. Deciding it once is the whole point: a static mesh can select its
        // level inside submission because nothing deforms it first, but a skinned or
        // morphing entity has a CPU deformation pass that must write to the same mesh
        // the renderer is about to draw. Selecting in two places would let the morph
        // pass deform LOD 0 while the renderer drew LOD 2.
        //
        // -1 means "no animated selection this frame" — the entity is not animated,
        // the group is disabled, or selection found nothing.
        //
        // Transient — excluded from copy & equality, like m_GeneratedLODHandles.
        OLO_SERIALIZE(Skip)
        i32 m_ActiveAnimatedLOD = -1;
        OLO_SERIALIZE(Skip)
        Ref<Mesh> m_ActiveAnimatedMesh;
        // The level last REFUSED for carrying no bone stream, so that refusal is
        // logged once per level rather than once per frame. Not m_ActiveAnimatedLOD:
        // a refusal writes -1 into that, so it can never equal the refused level.
        OLO_SERIALIZE(Skip)
        i32 m_RefusedAnimatedLOD = -1;

        LODGroupComponent() = default;
        LODGroupComponent(const LODGroupComponent& other)
            : m_LODGroup(other.m_LODGroup), m_Enabled(other.m_Enabled), m_AutoGenerated(other.m_AutoGenerated)
        {
        }
        LODGroupComponent& operator=(const LODGroupComponent& other)
        {
            if (this != &other)
            {
                m_LODGroup = other.m_LODGroup;
                m_Enabled = other.m_Enabled;
                m_AutoGenerated = other.m_AutoGenerated;
            }
            return *this;
        }
        LODGroupComponent(LODGroupComponent&&) noexcept = default;
        LODGroupComponent& operator=(LODGroupComponent&&) noexcept = default;

        auto operator==(const LODGroupComponent& other) const -> bool
        {
            return m_LODGroup == other.m_LODGroup && m_Enabled == other.m_Enabled &&
                   m_AutoGenerated == other.m_AutoGenerated;
        }
    };

    // ── Tile Renderer ────────────────────────────────────────────────────

    struct TileRendererComponent
    {
        static constexpr u32 MaxGridDimension = 256;

        Ref<Mesh> TileMesh;
        u32 Width = 16;
        u32 Height = 16;
        f32 TileSize = 1.0f;
        TArray<Material> Materials;
        TArray<u8> MaterialIDs;

        TileRendererComponent()
        {
            MaterialIDs.SetNumZeroed(Width * Height);
            Materials.Emplace_GetRef();
        }
        TileRendererComponent(const TileRendererComponent&) = default;

        // Resize grid preserving existing cell data at their (row, column) positions.
        void ResizeGrid(u32 newWidth, u32 newHeight)
        {
            newWidth = std::clamp(newWidth, 1u, MaxGridDimension);
            newHeight = std::clamp(newHeight, 1u, MaxGridDimension);
            if (newWidth == Width && newHeight == Height)
                return;

            TArray<u8> newIDs;
            newIDs.SetNumZeroed(static_cast<i32>(newWidth * newHeight));
            u32 copyW = std::min(Width, newWidth);
            u32 copyH = std::min(Height, newHeight);
            for (u32 row = 0; row < copyH; ++row)
            {
                sizet srcRowStart = static_cast<sizet>(row) * Width;
                sizet numIDs = static_cast<sizet>(MaterialIDs.Num());
                sizet available = (srcRowStart < numIDs) ? (numIDs - srcRowStart) : 0;
                sizet bytesToCopy = std::min<sizet>(copyW, available);
                if (bytesToCopy > 0)
                    std::memcpy(&newIDs[row * newWidth], &MaterialIDs[srcRowStart], bytesToCopy);
            }

            Width = newWidth;
            Height = newHeight;
            MaterialIDs = std::move(newIDs);
        }

        // Manual operator== for undo tracking (Material lacks defaulted ==).
        // Uses bitwise comparison for floats (intentional: detect any change for undo).
        auto operator==(const TileRendererComponent& other) const -> bool
        {
            if (TileMesh != other.TileMesh || Width != other.Width ||
                Height != other.Height || MaterialIDs != other.MaterialIDs)
                return false;
            if (!Math::BitwiseEqual(TileSize, other.TileSize))
                return false;
            const auto materialCount = Materials.Num();
            if (materialCount != other.Materials.Num())
                return false;
            for (i32 i = 0; i < materialCount; ++i)
            {
                if (!Math::BitwiseEqual(Materials[i].GetBaseColorFactor(), other.Materials[i].GetBaseColorFactor()))
                    return false;
                if (!Math::BitwiseEqual(Materials[i].GetMetallicFactor(), other.Materials[i].GetMetallicFactor()))
                    return false;
                if (!Math::BitwiseEqual(Materials[i].GetRoughnessFactor(), other.Materials[i].GetRoughnessFactor()))
                    return false;
                if (Materials[i].GetFlags() != other.Materials[i].GetFlags())
                    return false;
            }
            return true;
        }
    };

    // ── Networking ───────────────────────────────────────────────────────

    enum class ENetworkAuthority : u8
    {
        Server = 0,
        Client,
        Shared
    };

    struct NetworkIdentityComponent
    {
        u32 OwnerClientID = 0;
        ENetworkAuthority Authority = ENetworkAuthority::Server;
        bool IsReplicated = true;

        NetworkIdentityComponent() = default;
        NetworkIdentityComponent(const NetworkIdentityComponent&) = default;
        NetworkIdentityComponent& operator=(const NetworkIdentityComponent&) = default;
        NetworkIdentityComponent(NetworkIdentityComponent&&) noexcept = default;
        NetworkIdentityComponent& operator=(NetworkIdentityComponent&&) noexcept = default;

        auto operator==(const NetworkIdentityComponent&) const -> bool = default;
    };

    struct NetworkInterestComponent
    {
        f32 RelevanceRadius = 0.0f; // 0 = always relevant (no distance culling)
        u32 InterestGroup = 0;      // 0 = default group (always included)

        NetworkInterestComponent() = default;
        NetworkInterestComponent(const NetworkInterestComponent&) = default;
        NetworkInterestComponent& operator=(const NetworkInterestComponent&) = default;
        NetworkInterestComponent(NetworkInterestComponent&&) noexcept = default;
        NetworkInterestComponent& operator=(NetworkInterestComponent&&) noexcept = default;

        auto operator==(const NetworkInterestComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };

    // ── MMO Networking Components ────────────────────────────────────

    // Phasing visibility filter — entities with matching PhaseID are visible.
    // PhaseID 0 means visible to all (default).
    struct PhaseComponent
    {
        u32 PhaseID = 0;

        PhaseComponent() = default;
        PhaseComponent(const PhaseComponent&) = default;
        PhaseComponent& operator=(const PhaseComponent&) = default;
        PhaseComponent(PhaseComponent&&) noexcept = default;
        PhaseComponent& operator=(PhaseComponent&&) noexcept = default;

        auto operator==(const PhaseComponent&) const -> bool = default;
    };

    // Instance portal — interaction triggers instance creation or join.
    struct InstancePortalComponent
    {
        u32 TargetZoneID = 0;
        u8 InstanceType = 0; // Maps to EInstanceType
        u32 MaxPlayers = 5;

        InstancePortalComponent() = default;
        InstancePortalComponent(const InstancePortalComponent&) = default;
        InstancePortalComponent& operator=(const InstancePortalComponent&) = default;
        InstancePortalComponent(InstancePortalComponent&&) noexcept = default;
        InstancePortalComponent& operator=(InstancePortalComponent&&) noexcept = default;

        auto operator==(const InstancePortalComponent&) const -> bool = default;
    };

    // Per-entity network update detail level.
    enum class ENetworkLOD : u8
    {
        Full = 0, // All components replicated
        Reduced,  // Position only (skip rotation/scale)
        Minimal,  // Position at reduced rate
        Dormant   // No updates sent
    };

    struct NetworkLODComponent
    {
        ENetworkLOD Level = ENetworkLOD::Full;

        NetworkLODComponent() = default;
        NetworkLODComponent(const NetworkLODComponent&) = default;
        NetworkLODComponent& operator=(const NetworkLODComponent&) = default;
        NetworkLODComponent(NetworkLODComponent&&) noexcept = default;
        NetworkLODComponent& operator=(NetworkLODComponent&&) noexcept = default;

        auto operator==(const NetworkLODComponent&) const -> bool = default;
    };

    // ----- Dialogue -----

    struct DialogueComponent
    {
        AssetHandle m_DialogueTree = 0;
        bool m_AutoTrigger = false;
        f32 m_TriggerRadius = 3.0f;
        // Not in scene YAML: an authored NPC has not talked yet. The save-game
        // carries it, so a finished TriggerOnce conversation stays finished
        // after Continue (#1712). Copies reset it: Play starts from the
        // authored scene, and a duplicated NPC has not talked either.
        OLO_SERIALIZE(Skip)
        bool m_HasTriggered = false;
        bool m_TriggerOnce = true;

        DialogueComponent() = default;
        DialogueComponent(const DialogueComponent& other)
            : m_DialogueTree(other.m_DialogueTree), m_AutoTrigger(other.m_AutoTrigger), m_TriggerRadius(other.m_TriggerRadius), m_HasTriggered(false), m_TriggerOnce(other.m_TriggerOnce)
        {
        }
        DialogueComponent& operator=(const DialogueComponent& other)
        {
            if (this != &other)
            {
                m_DialogueTree = other.m_DialogueTree;
                m_AutoTrigger = other.m_AutoTrigger;
                m_TriggerRadius = other.m_TriggerRadius;
                m_HasTriggered = false;
                m_TriggerOnce = other.m_TriggerOnce;
            }
            return *this;
        }

        // Manual operator== — AssetHandle is UUID (C2666); runtime
        // m_HasTriggered intentionally excluded so undo treats authoring
        // changes as the only difference.
        auto operator==(const DialogueComponent& other) const -> bool
        {
            return static_cast<u64>(m_DialogueTree) == static_cast<u64>(other.m_DialogueTree) && m_AutoTrigger == other.m_AutoTrigger && Math::BitwiseEqual(m_TriggerRadius, other.m_TriggerRadius) && m_TriggerOnce == other.m_TriggerOnce;
        }
    };

    // Node-graph gameplay logic (issue #634). The graph itself is the asset; this
    // component says WHICH graph runs on this entity and lets the author override
    // individual blackboard defaults per placement.
    //
    // The live VM instance is deliberately NOT stored here — it lives in the
    // per-scene VisualScriptSystem, keyed by entity UUID. Keeping it out means
    // this component stays cheaply copyable (Scene::Copy, prefab instancing and
    // the editor's undo snapshot all copy components) and that a copy can never
    // duplicate per-tick VM state.
    struct VisualScriptComponent
    {
        OLO_PROPERTY()
        AssetHandle m_Graph = 0;
        OLO_PROPERTY()
        bool m_Enabled = true;

        // Per-entity overrides of the graph asset's variable defaults, keyed by
        // variable name. std::map (ordered) so the serialized order is stable and
        // a save -> load -> save round trip is byte-identical.
        //
        // This member is what makes the component INELIGIBLE for the generated
        // SceneSerializer block: OloHeaderTool's classifier does not recognise
        // std::map, so it skips the whole component and the hand-written blocks
        // in SceneSerializer.cpp are the only path. See CLAUDE.md's Definition of
        // done and docs/agent-rules/component-serializer-codegen.md.
        std::map<std::string, VisualScript::PinValue> m_VariableOverrides;

        // All four explicitly defaulted. Declaring only the COPY operations would
        // suppress implicit move generation, so every "move" of this component
        // would deep-copy m_VariableOverrides instead — and Scene::Copy, prefab
        // instancing and the editor's undo snapshot all move components around.
        VisualScriptComponent() = default;
        VisualScriptComponent(const VisualScriptComponent&) = default;
        VisualScriptComponent& operator=(const VisualScriptComponent&) = default;
        VisualScriptComponent(VisualScriptComponent&&) noexcept = default;
        VisualScriptComponent& operator=(VisualScriptComponent&&) noexcept = default;

        // Hand-written, not defaulted: AssetHandle is UUID, and a defaulted
        // operator== hits the UUID C2666 ambiguity under MSVC (see
        // docs/agent-rules/cpp-coding-quality.md section 7).
        auto operator==(const VisualScriptComponent& other) const -> bool
        {
            return static_cast<u64>(m_Graph) == static_cast<u64>(other.m_Graph) && m_Enabled == other.m_Enabled && m_VariableOverrides == other.m_VariableOverrides;
        }
    };

    enum class DialogueState : u8
    {
        Inactive,
        Displaying,       // showing text, waiting for advance input
        WaitingForChoice, // showing choices, waiting for selection
        Processing        // evaluating condition/action nodes (single frame)
    };

    struct DialogueStateComponent
    {
        UUID m_CurrentNodeID = 0;
        DialogueState m_State = DialogueState::Inactive;
        std::string m_CurrentText;
        std::string m_CurrentSpeaker;
        TArray<DialogueChoice> m_AvailableChoices;
        i32 m_SelectedChoiceIndex = -1;
        i32 m_HoveredChoiceIndex = -1;
        f32 m_TextRevealProgress = 0.0f; // 0..1 for typewriter effect
        f32 m_TextRevealSpeed = 30.0f;   // characters per second

        DialogueStateComponent() = default;

        // Manual operator== — UUID's implicit u64 conversion makes a defaulted
        // one ambiguous (C2666). Gives the component an editor undo tier (#1412).
        auto operator==(const DialogueStateComponent& other) const -> bool
        {
            return static_cast<u64>(m_CurrentNodeID) == static_cast<u64>(other.m_CurrentNodeID) &&
                   m_State == other.m_State && m_CurrentText == other.m_CurrentText &&
                   m_CurrentSpeaker == other.m_CurrentSpeaker && m_AvailableChoices == other.m_AvailableChoices &&
                   m_SelectedChoiceIndex == other.m_SelectedChoiceIndex &&
                   m_HoveredChoiceIndex == other.m_HoveredChoiceIndex &&
                   Math::BitwiseEqual(m_TextRevealProgress, other.m_TextRevealProgress) &&
                   Math::BitwiseEqual(m_TextRevealSpeed, other.m_TextRevealSpeed);
        }
    };

    // ----- Navigation -----

    struct NavMeshBoundsComponent
    {
        OLO_PROPERTY()
        glm::vec3 m_Min = { -100.0f, -10.0f, -100.0f };
        OLO_PROPERTY()
        glm::vec3 m_Max = { 100.0f, 50.0f, 100.0f };

        // Off-mesh links authored for this navmesh region: point-to-point
        // connections (jump/drop/ladder/teleport) the bake stamps into the
        // Detour navmesh so agents can cross gaps the walkable surface can't
        // span. Not OLO_PROPERTY-annotated — a vector-of-structs isn't a
        // scriptable scalar; scene/save serialization carries it instead.
        TArray<OffMeshLink> m_Links;

        NavMeshBoundsComponent() = default;
        NavMeshBoundsComponent(const NavMeshBoundsComponent&) = default;

        // Explicit field compare — the m_Links vector makes this no longer
        // trivially copyable, so Math::BitwiseEqual(*this, other) (which
        // static_asserts trivially-copyable) can't be used wholesale.
        auto operator==(const NavMeshBoundsComponent& other) const -> bool
        {
            return Math::BitwiseEqual(m_Min, other.m_Min) && Math::BitwiseEqual(m_Max, other.m_Max) && m_Links == other.m_Links;
        }
    };

    struct NavAgentComponent
    {
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 100.0f)
        f32 m_Radius = 0.5f;
        OLO_SERIALIZE(Clamp, Min = 0.01f, Max = 100.0f)
        f32 m_Height = 2.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_MaxSpeed = 3.5f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 1000.0f)
        f32 m_Acceleration = 8.0f;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_StoppingDistance = 0.1f;
        i32 m_AvoidancePriority = 50;
        OLO_PROPERTY()
        bool m_LockYAxis = false; // When true, navigation only moves on XZ plane
        // Who moves the agent (issue #1559). Off (the default): navigation moves
        // the transform along the path at m_MaxSpeed. On: the entity's animation
        // root motion moves it, and navigation only TURNS it -- its local +Z,
        // the glTF forward -- toward the next corner at m_TurnSpeed and judges
        // arrival. One owner of the translation per tick, so a character's
        // planted feet travel at the speed its clip was authored for. Such an
        // agent follows its own corners and does not join the crowd, whose
        // simulation would move it a second time.
        OLO_PROPERTY()
        bool m_UseRootMotion = false;
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0.0f, Max = 100.0f)
        f32 m_TurnSpeed = 6.0f; // rad/s, root-motion agents only

        // Runtime state (not serialized)
        OLO_PROPERTY(Name = "TargetPosition", Type = "vec3", Set = "comp.m_TargetPosition = {v}; comp.m_HasTarget = true; comp.m_HasPath = false; comp.m_TargetUnreachable = false")
        OLO_SERIALIZE(Skip)
        glm::vec3 m_TargetPosition = { 0.0f, 0.0f, 0.0f };
        OLO_SERIALIZE(Skip)
        bool m_HasTarget = false;
        OLO_SERIALIZE(Skip)
        bool m_HasPath = false;
        OLO_SERIALIZE(Skip)
        TArray<glm::vec3> m_PathCorners;
        OLO_SERIALIZE(Skip)
        u32 m_CurrentCornerIndex = 0;
        OLO_SERIALIZE(Skip)
        i32 m_CrowdAgentId = -1;
        // The composed ECS position published after crowd writeback. A changed
        // position next tick is an external move (including a moving parent).
        OLO_SERIALIZE(Skip)
        glm::vec3 m_LastCrowdWorldPosition{};
        // Set by NavigationSystem when the current target can only be reached partially
        // (unreachable / off-navmesh / disconnected). Terminal signal for consumers so
        // they stop re-issuing an impossible target — see BTMoveTo and NavAgentComponent_IsTargetUnreachable.
        OLO_SERIALIZE(Skip)
        bool m_TargetUnreachable = false;

        NavAgentComponent() = default;
        NavAgentComponent(const NavAgentComponent& other)
            : m_Radius(other.m_Radius), m_Height(other.m_Height), m_MaxSpeed(other.m_MaxSpeed),
              m_Acceleration(other.m_Acceleration), m_StoppingDistance(other.m_StoppingDistance),
              m_AvoidancePriority(other.m_AvoidancePriority), m_LockYAxis(other.m_LockYAxis),
              m_UseRootMotion(other.m_UseRootMotion), m_TurnSpeed(other.m_TurnSpeed)
        {
        }
        NavAgentComponent& operator=(const NavAgentComponent& other)
        {
            if (this != &other)
            {
                m_Radius = other.m_Radius;
                m_Height = other.m_Height;
                m_MaxSpeed = other.m_MaxSpeed;
                m_Acceleration = other.m_Acceleration;
                m_StoppingDistance = other.m_StoppingDistance;
                m_AvoidancePriority = other.m_AvoidancePriority;
                m_LockYAxis = other.m_LockYAxis;
                m_UseRootMotion = other.m_UseRootMotion;
                m_TurnSpeed = other.m_TurnSpeed;
                m_TargetPosition = {};
                m_HasTarget = false;
                m_HasPath = false;
                m_PathCorners.Reset();
                m_CurrentCornerIndex = 0;
                m_CrowdAgentId = -1;
                m_LastCrowdWorldPosition = {};
                m_TargetUnreachable = false;
            }
            return *this;
        }
        NavAgentComponent(NavAgentComponent&& other) noexcept
            : m_Radius(other.m_Radius), m_Height(other.m_Height), m_MaxSpeed(other.m_MaxSpeed),
              m_Acceleration(other.m_Acceleration), m_StoppingDistance(other.m_StoppingDistance),
              m_AvoidancePriority(other.m_AvoidancePriority), m_LockYAxis(other.m_LockYAxis),
              m_UseRootMotion(other.m_UseRootMotion), m_TurnSpeed(other.m_TurnSpeed)
        {
        }
        NavAgentComponent& operator=(NavAgentComponent&& other) noexcept
        {
            if (this != &other)
            {
                m_Radius = other.m_Radius;
                m_Height = other.m_Height;
                m_MaxSpeed = other.m_MaxSpeed;
                m_Acceleration = other.m_Acceleration;
                m_StoppingDistance = other.m_StoppingDistance;
                m_AvoidancePriority = other.m_AvoidancePriority;
                m_LockYAxis = other.m_LockYAxis;
                m_UseRootMotion = other.m_UseRootMotion;
                m_TurnSpeed = other.m_TurnSpeed;
                m_TargetPosition = {};
                m_HasTarget = false;
                m_HasPath = false;
                m_PathCorners.Reset();
                m_CurrentCornerIndex = 0;
                m_CrowdAgentId = -1;
                m_LastCrowdWorldPosition = {};
                m_TargetUnreachable = false;
            }
            return *this;
        }

        // Compares serialized fields only — runtime navigation state is
        // intentionally excluded (it's path-finder-managed, not authoring-visible).
        auto operator==(const NavAgentComponent& other) const -> bool
        {
            return Math::BitwiseEqual(m_Radius, other.m_Radius) && Math::BitwiseEqual(m_Height, other.m_Height) && Math::BitwiseEqual(m_MaxSpeed, other.m_MaxSpeed) && Math::BitwiseEqual(m_Acceleration, other.m_Acceleration) && Math::BitwiseEqual(m_StoppingDistance, other.m_StoppingDistance) && m_AvoidancePriority == other.m_AvoidancePriority && m_LockYAxis == other.m_LockYAxis && m_UseRootMotion == other.m_UseRootMotion && Math::BitwiseEqual(m_TurnSpeed, other.m_TurnSpeed);
        }
    };

    // Renders a floating health/mana bar above an entity.
    // Values are read automatically from AbilityComponent at render time.
    struct NameplateComponent
    {
        OLO_PROPERTY()
        bool m_Enabled = true;
        OLO_PROPERTY()
        bool m_ShowHealthBar = true;
        OLO_PROPERTY()
        bool m_ShowManaBar = false;
        // Explicit padding (issue #1019): operator== is a whole-object memcmp, so
        // no byte may be unnamed. See BitwiseEqualLayoutTest.
        OLO_SERIALIZE(Skip)
        u8 Pad0 = 0;
        OLO_PROPERTY()
        glm::vec3 m_WorldOffset = { 0.0f, 2.0f, 0.0f };
        OLO_PROPERTY()
        glm::vec2 m_BarSize = { 160.0f, 12.0f };
        OLO_PROPERTY()
        glm::vec4 m_HealthBarColor = { 0.2f, 0.8f, 0.2f, 1.0f };
        OLO_PROPERTY()
        glm::vec4 m_ManaBarColor = { 0.2f, 0.4f, 0.9f, 1.0f };
        OLO_PROPERTY()
        glm::vec4 m_BarBackgroundColor = { 0.15f, 0.15f, 0.15f, 0.85f };
        OLO_PROPERTY()
        f32 m_ManaBarGap = 2.0f; // pixels between HP and mana bar

        NameplateComponent() = default;
        NameplateComponent(const NameplateComponent&) = default;

        auto operator==(const NameplateComponent& other) const -> bool
        {
            return Math::BitwiseEqual(*this, other);
        }
    };
    static_assert(sizeof(NameplateComponent) == 76, "NameplateComponent must have no padding: see BitwiseEqualLayoutTest");

    template<typename... Component>
    struct ComponentGroup
    {
    };

    // The AllComponents type list is generated by OloHeaderTool from every
    // `struct *Component` definition under OloEngine/src — declare a component
    // anywhere in the tree and it is registered here automatically on the next
    // build (no hand-edit). This collapses one of the six ECS component
    // touch-points documented in CLAUDE.md into codegen. The generator excludes
    // entity-identity / runtime-derived components (see
    // ComponentTupleCoverageTest::kNotInTuple), which still guards this file in
    // both directions. Do not hand-edit the generated .inl.
#include "OloEngine/Scene/Generated/AllComponents.Generated.inl"
} // namespace OloEngine
