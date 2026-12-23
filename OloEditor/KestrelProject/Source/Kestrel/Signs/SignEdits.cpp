#include "OloEnginePCH.h"

#include "Kestrel/Signs/SignEdits.h"

#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Signs/SignLayout.h"
#include "Kestrel/Simulation/KestrelSimulation.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameCommands.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace Kestrel::Signs
{
    using namespace OloEngine;

    namespace
    {
        using Component = KestrelSignEditsComponent;
        using Verdict = GameCommandVerdict;

        constexpr u32 kSaveBlockVersion = 1;
        // More than the signs of any resort the piste network can hold on screen.
        constexpr u32 kMaxEdits = 1u << 16;

        // `Found` is Component, const for a const scene. The lowest entity ID wins, as for
        // every other world component.
        template<typename Found, typename AnyScene>
        Found* FindIn(AnyScene& scene)
        {
            Found* found = nullptr;
            u64 lowest = 0;
            auto view = scene.template GetAllEntitiesWith<IDComponent, Component>();
            for (const auto entity : view)
            {
                const auto id = static_cast<u64>(view.template get<IDComponent>(entity).ID);
                if (!found || id < lowest)
                {
                    found = &view.template get<Component>(entity);
                    lowest = id;
                }
            }
            return found;
        }

        i32 Centimetres(f32 metres)
        {
            return static_cast<i32>(std::lround(static_cast<f64>(metres) * 100.0));
        }

        void SerializeSave(FArchive& ar, Component& signs)
        {
            u32 version = kSaveBlockVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveBlockVersion)
            {
                OLO_ERROR("[Kestrel.Signs] The save's moved signs are format {}; this build reads format {}. Load a save made by this build.",
                          version, kSaveBlockVersion);
                ar.SetError();
                return;
            }
            u32 count = static_cast<u32>(signs.Edits.Num());
            ar << count;
            if (ar.IsLoading())
            {
                if (ar.IsError() || count > kMaxEdits)
                {
                    OLO_ERROR("[Kestrel.Signs] The save's list of moved signs is truncated or too long ({}).", count);
                    ar.SetError();
                    return;
                }
                signs.Edits.Reset();
            }
            for (u32 i = 0; i < count; ++i)
            {
                Edit edit = ar.IsLoading() ? Edit{} : signs.Edits[static_cast<i32>(i)];
                ar << edit.Sign << edit.Object << edit.HomeX << edit.HomeZ << edit.X << edit.Z << edit.Removed;
                if (!ar.IsLoading())
                    continue;
                const bool ordered = signs.Edits.IsEmpty() || signs.Edits.Last().Sign < edit.Sign;
                if (ar.IsError() || edit.Sign == 0 || !ordered)
                {
                    OLO_ERROR("[Kestrel.Signs] The save's list of moved signs is damaged.");
                    signs.Edits.Reset();
                    ar.SetError();
                    return;
                }
                signs.Edits.Add(edit);
            }
            if (ar.IsLoading())
                ++signs.Revision;
        }

        Verdict Validate(const Scene& scene, const SignCommand& command)
        {
            if (command.Reserved != 0 || command.Action > static_cast<u32>(EditAction::RestoreAll))
                return Verdict::Refuse("Move a sign, remove it or put all signs back.");
            if (static_cast<EditAction>(command.Action) == EditAction::RestoreAll)
            {
                return EditsOf(scene).empty() ? Verdict::Refuse("Every sign stands where the game put it.") : Verdict::Accept();
            }
            const bool moves = static_cast<EditAction>(command.Action) == EditAction::Move;
            if (const auto reason = CheckEdit(scene, command.Sign, moves ? std::optional(glm::dvec2(command.X, command.Z) * 0.01) : std::nullopt); !reason.empty())
                return Verdict::Refuse(std::string(reason));
            return Verdict::Accept();
        }

        void Apply(Scene& scene, const SignCommand& command)
        {
            auto* signs = FindIn<Component>(scene);
            if (!signs)
                signs = &Simulation::WorldEntity(scene).AddComponent<Component>();
            ++signs->Revision;
            if (static_cast<EditAction>(command.Action) == EditAction::RestoreAll)
            {
                signs->Edits.Reset();
                return;
            }
            const auto home = HomeOf(scene, command.Sign);
            if (!home)
                return; // validated just before
            Edit edit;
            edit.Sign = command.Sign;
            edit.Object = home->Object;
            edit.HomeX = Centimetres(home->Position.x);
            edit.HomeZ = Centimetres(home->Position.z);
            edit.X = command.X;
            edit.Z = command.Z;
            edit.Removed = static_cast<EditAction>(command.Action) == EditAction::Remove;
            const auto at = std::ranges::lower_bound(signs->Edits, command.Sign, {}, &Edit::Sign);
            const i32 index = static_cast<i32>(at - signs->Edits.begin());
            if (at != signs->Edits.end() && at->Sign == command.Sign)
                signs->Edits[index] = edit;
            else
                signs->Edits.Insert(edit, index);
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        // The sign nearest a point on the ground (absolute metres), within an arm's length or
        // two; 0 for none. Reads the signs as they are shown.
        u64 GetSignAt(const glm::vec3* hit, glm::vec3* place, MonoString** name)
        {
            *name = nullptr;
            *place = glm::vec3(0.0f);
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* shown = scene && hit ? GuestCrowd::SignFrame(*scene) : nullptr;
            if (!shown)
                return 0;
            f32 nearest = 3.0f;
            u64 sign = 0;
            std::string text;
            const auto consider = [&](u64 id, const glm::vec3& at, const auto& describe)
            {
                const f32 distance = glm::length(glm::vec2(at.x - hit->x, at.z - hit->z));
                if (distance >= nearest)
                    return;
                nearest = distance;
                sign = id;
                *place = at;
                text = describe();
            };
            for (const Signpost& post : shown->Signs.Posts)
            {
                consider(post.Id, post.Position, [&]()
                         { return "Signpost: " + (post.Boards.IsEmpty() ? std::string() : post.Boards[0].Text.ToStdString()); });
            }
            for (const Marker& marker : shown->Signs.Markers)
            {
                consider(marker.Id, marker.Position, [&]()
                         { return "Marker of run " + std::to_string(marker.Number) + ": " + marker.Name.ToStdString(); });
            }
            if (sign != 0)
                *name = ScriptEngine::CreateString(text.c_str());
            return sign;
        }
#endif
    } // namespace

    std::span<const Edit> EditsOf(const Scene& scene)
    {
        const auto* signs = FindIn<const Component>(scene);
        return signs ? std::span<const Edit>(signs->Edits.GetData(), static_cast<sizet>(signs->Edits.Num())) : std::span<const Edit>{};
    }

    u64 EditRevision(const Scene& scene)
    {
        const auto* signs = FindIn<const Component>(scene);
        return signs ? signs->Revision : 0;
    }

    void RegisterEdits(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddCommand<SignCommand>(std::string(kEditCommand), &Validate, &Apply);
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Signs_GetAt", reinterpret_cast<const void*>(&GetSignAt));
#endif
    }
} // namespace Kestrel::Signs
