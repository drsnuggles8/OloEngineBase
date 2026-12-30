#include "OloEnginePCH.h"

#include "Kestrel/Names/KestrelNames.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/ScriptText.h"
#include "Kestrel/Simulation/KestrelSimulation.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameCommands.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <format>
#include <optional>

namespace Kestrel::Names
{
    using namespace OloEngine;

    namespace
    {
        using Component = KestrelNamesComponent;
        using Construction::Record;
        using Verdict = GameCommandVerdict;

        constexpr u32 kSaveBlockVersion = 1;
        // More than any resort holds, and more steps than anybody takes back.
        constexpr u32 kMaxGiven = 1u << 20;
        constexpr i32 kMaxChanges = 100;

        // The lowest entity ID wins, as for every other world component.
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

        // The length of the UTF-8 character at the front of `text`, or 0 for none that is well formed.
        sizet CharacterLength(std::string_view text)
        {
            const auto at = [&](sizet i)
            { return static_cast<u8>(text[i]); };
            const u8 lead = at(0);
            if (lead < 0x80)
                return 1;
            const sizet length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3
                                                                 : 2;
            if (lead < 0xC2 || lead > 0xF4 || text.size() < length)
                return 0;
            for (sizet i = 1; i < length; ++i)
            {
                if ((at(i) & 0xC0) != 0x80)
                    return 0;
            }
            // Longer than it needs to be, half of a surrogate pair, or past the last character.
            const u8 second = at(1);
            const bool wrong = (lead == 0xE0 && second < 0xA0) || (lead == 0xED && second > 0x9F) || (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second > 0x8F);
            return wrong ? 0 : length;
        }

        // Something to read on one line: no control characters, and not only spaces.
        bool IsName(std::string_view text)
        {
            bool visible = false;
            u32 letters = 0;
            if (text.size() >= kNameStorage)
                return false;
            while (!text.empty())
            {
                const sizet length = CharacterLength(text);
                const auto lead = static_cast<u8>(text.front());
                if (length == 0 || lead < 0x20 || lead == 0x7F || ++letters > kMaxLetters)
                    return false;
                visible |= lead != ' ';
                text.remove_prefix(length);
            }
            return visible;
        }

        const Record* FindRecord(const KestrelConstructionComponent& site, u64 id)
        {
            const auto it = std::ranges::lower_bound(site.Records, id, {}, &Record::Id);
            return it != site.Records.end() && it->Id == id ? &*it : nullptr;
        }

        const Record* FindPresent(const Scene& scene, u64 id)
        {
            const auto* site = Construction::Find(scene);
            const auto* record = site ? FindRecord(*site, id) : nullptr;
            return record && record->Present ? record : nullptr;
        }

        // Levelled ground and clearings have no panel.
        bool HasName(const Record& record)
        {
            return record.Kind == Construction::Kind::Building || record.Kind == Construction::Kind::Lift || record.Trail.Piste != 0;
        }

        // The name the game gives it.
        std::string OwnName(const Scene& scene, const Record& record)
        {
            if (record.Kind == Construction::Kind::Lift)
                return std::format("Lift #{}", record.Id);
            if (record.Kind == Construction::Kind::Trail)
                return record.Trail.Name.IsEmpty() ? std::format("Piste #{}", record.Id) : std::string(record.Trail.Name.ToView());
            const auto content = Content::ForScene(scene);
            const auto* definition = content ? content->Find(record.Definition.ToView()) : nullptr;
            const auto name = definition ? definition->GetString("Name") : std::nullopt;
            return name ? std::string(*name) : std::string(Construction::KindName(record.Kind));
        }

        std::string_view GivenIn(const Component& names, u64 record)
        {
            const auto it = std::ranges::lower_bound(names.Given, record, {}, &Given::Record);
            return it != names.Given.end() && it->Record == record ? it->Name.ToView() : std::string_view{};
        }

        void Give(Component& names, u64 record, const FString& name)
        {
            const auto it = std::ranges::lower_bound(names.Given, record, {}, &Given::Record);
            const i32 index = static_cast<i32>(it - names.Given.begin());
            const bool has = it != names.Given.end() && it->Record == record;
            if (has && name.IsEmpty())
                names.Given.RemoveAt(index);
            else if (has)
                names.Given[index].Name = name;
            else if (!name.IsEmpty())
                names.Given.Insert(Given{ record, name }, index);
            ++names.Revision;
        }

        // Names and steps of what was demolished, or undone for good.
        void Prune(Component& names, const KestrelConstructionComponent& site)
        {
            const auto gone = [&](const auto& row)
            { return FindRecord(site, row.Record) == nullptr; };
            names.Given.RemoveAll(gone);
            names.Undo.RemoveAll(gone);
            names.Redo.RemoveAll(gone);
            names.Site.RemoveAll(gone);
        }

        void Remember(Component& names, Change change)
        {
            change.At = ++names.Steps;
            if (names.Undo.Num() >= kMaxChanges)
                names.Undo.RemoveAt(0, names.Undo.Num() - kMaxChanges + 1);
            names.Undo.Add(std::move(change));
        }

        // When the site last did something with the record; 0 before the first renaming.
        u64 StampOf(const Component& names, u64 record)
        {
            const auto it = std::ranges::find(names.Site, record, &SiteStamp::Record);
            return it != names.Site.end() ? it->At : 0;
        }

        void SerializeText(FArchive& ar, FString& text, bool mayBeEmpty)
        {
            ar << text;
            if (ar.IsLoading() && !ar.IsError() && !(text.IsEmpty() ? mayBeEmpty : IsName(text.ToView())))
                ar.SetError();
        }

        void SerializeChanges(FArchive& ar, TArray<Change>& changes)
        {
            u32 count = static_cast<u32>(changes.Num());
            ar << count;
            if (ar.IsLoading())
            {
                changes.Reset();
                if (ar.IsError() || count > static_cast<u32>(kMaxChanges))
                {
                    ar.SetError();
                    return;
                }
            }
            for (u32 i = 0; i < count && !ar.IsError(); ++i)
            {
                Change change = ar.IsLoading() ? Change{} : changes[static_cast<i32>(i)];
                ar << change.Record << change.At;
                SerializeText(ar, change.Before, true);
                SerializeText(ar, change.After, true);
                if (ar.IsLoading() && !ar.IsError())
                    changes.Add(std::move(change));
            }
        }

        void SerializeSave(FArchive& ar, Component& names)
        {
            u32 version = kSaveBlockVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveBlockVersion)
            {
                OLO_ERROR("[Kestrel.Names] The save's names are format {}; this build reads format {}. Load a save made by this build.",
                          version, kSaveBlockVersion);
                ar.SetError();
                return;
            }
            u32 count = static_cast<u32>(names.Given.Num());
            ar << count;
            if (ar.IsLoading())
            {
                names.Given.Reset();
                if (count > kMaxGiven)
                    ar.SetError();
            }
            for (u32 i = 0; i < count && !ar.IsError(); ++i)
            {
                Given row = ar.IsLoading() ? Given{} : names.Given[static_cast<i32>(i)];
                ar << row.Record;
                SerializeText(ar, row.Name, false);
                if (!ar.IsLoading() || ar.IsError())
                    continue;
                if (row.Record == 0 || (!names.Given.IsEmpty() && names.Given.Last().Record >= row.Record))
                    ar.SetError();
                names.Given.Add(std::move(row));
            }
            SerializeChanges(ar, names.Undo);
            SerializeChanges(ar, names.Redo);
            ar << names.Steps;
            u32 stamps = static_cast<u32>(names.Site.Num());
            ar << stamps;
            if (ar.IsLoading())
            {
                names.Site.Reset();
                if (stamps > kMaxGiven)
                    ar.SetError();
            }
            for (u32 i = 0; i < stamps && !ar.IsError(); ++i)
            {
                SiteStamp stamp = ar.IsLoading() ? SiteStamp{} : names.Site[static_cast<i32>(i)];
                ar << stamp.Record << stamp.At;
                if (ar.IsLoading() && !ar.IsError())
                    names.Site.Add(stamp);
            }
            if (!ar.IsLoading())
                return;
            if (ar.IsError())
            {
                OLO_ERROR("[Kestrel.Names] The save's names of lifts, pistes and buildings are damaged.");
                names = {};
                return;
            }
            ++names.Revision;
        }

        std::optional<std::string_view> TextOf(const RenameCommand& command)
        {
            const auto end = std::ranges::find(command.Name, '\0');
            if (end == command.Name.end())
                return {};
            return std::string_view(command.Name.data(), static_cast<sizet>(end - command.Name.begin()));
        }

        Verdict Validate(const Scene& scene, const RenameCommand& command)
        {
            const auto* record = FindPresent(scene, command.Record);
            if (!record || !HasName(*record))
                return Verdict::Refuse("This is gone. Select something else.");
            const auto name = TextOf(command);
            if (!name || !IsName(*name))
                return Verdict::Refuse("Type a name, up to 32 letters long.");
            if (*name == Of(scene, *record))
                return Verdict::Refuse("It has this name already.");
            return Verdict::Accept();
        }

        void Apply(Scene& scene, const RenameCommand& command)
        {
            const auto* site = Construction::Find(scene);
            const auto* record = FindPresent(scene, command.Record);
            const auto name = TextOf(command);
            if (!site || !record || !name)
                return; // validated just before
            auto* names = FindIn<Component>(scene);
            if (!names)
                names = &Simulation::WorldEntity(scene).AddComponent<Component>();
            Prune(*names, *site);
            Change change;
            change.Record = command.Record;
            change.Before = FString(GivenIn(*names, command.Record));
            // The game's own name typed again is no name of the player's.
            if (*name != OwnName(scene, *record))
                change.After = FString(*name);
            Give(*names, command.Record, change.After);
            names->Redo.Reset();
            Remember(*names, std::move(change));
        }

        // The newest step back in `names`: of `selected`, or of anything that still stands.
        i32 LastUndo(const Scene& scene, const Component& names, u64 selected)
        {
            for (i32 i = names.Undo.Num() - 1; i >= 0; --i)
            {
                if (selected != 0 ? names.Undo[i].Record == selected : FindPresent(scene, names.Undo[i].Record) != nullptr)
                    return i;
            }
            return -1;
        }

        // The renaming taken back last, of what still stands.
        i32 LastRedo(const Scene& scene, const Component& names)
        {
            for (i32 i = names.Redo.Num() - 1; i >= 0; --i)
            {
                if (FindPresent(scene, names.Redo[i].Record))
                    return i;
            }
            return -1;
        }

        Verdict ValidateUndo(const Scene& scene, const HistoryCommand& command)
        {
            const auto* names = FindIn<const Component>(scene);
            if (!names || command.Record == 0 || !FindPresent(scene, command.Record) || LastUndo(scene, *names, command.Record) < 0)
                return Verdict::Refuse("There is nothing to undo here.");
            return Verdict::Accept();
        }

        void ApplyUndo(Scene& scene, const HistoryCommand& command)
        {
            auto* names = FindIn<Component>(scene);
            const i32 at = names ? LastUndo(scene, *names, command.Record) : -1;
            if (at < 0)
                return; // validated just before
            Change change = names->Undo[at];
            names->Undo.RemoveAt(at);
            Give(*names, change.Record, change.Before);
            change.At = ++names->Steps;
            names->Redo.Add(std::move(change));
        }

        Verdict ValidateRedo(const Scene& scene, const HistoryCommand& command)
        {
            return command.Record != 0 && NextRedo(scene) == command.Record ? Verdict::Accept() : Verdict::Refuse("There is nothing to do again.");
        }

        void ApplyRedo(Scene& scene, const HistoryCommand&)
        {
            auto* names = FindIn<Component>(scene);
            const i32 at = names ? LastRedo(scene, *names) : -1;
            if (at < 0)
                return; // validated just before
            Change change = names->Redo[at];
            names->Redo.RemoveAt(at);
            Give(*names, change.Record, change.After);
            Remember(*names, std::move(change));
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        u64 ScriptRevision()
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return scene ? Revision(*scene) : 0;
        }

        // Null for a thing with the game's own name.
        MonoString* ScriptGiven(u64 record)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            const std::string_view name = scene ? GivenTo(*scene, record) : std::string_view{};
            return name.empty() ? nullptr : ScriptText::ToMono(name);
        }

        // Whether any renaming can be taken back, now or after newer steps. Asked every frame.
        bool ScriptCanUndo()
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            const auto* names = scene ? FindIn<const Component>(*scene) : nullptr;
            return names && LastUndo(*scene, *names, 0) >= 0;
        }

        u64 ScriptNextUndo(u64 selected)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return scene ? NextUndo(*scene, selected) : 0;
        }

        u64 ScriptNextRedo()
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return scene ? NextRedo(*scene) : 0;
        }
#endif
    } // namespace

    std::string_view GivenTo(const Scene& scene, u64 record)
    {
        const auto* names = FindIn<const Component>(scene);
        return names ? GivenIn(*names, record) : std::string_view{};
    }

    std::string Of(const Scene& scene, const Record& record)
    {
        const auto given = GivenTo(scene, record.Id);
        return given.empty() ? OwnName(scene, record) : std::string(given);
    }

    std::string Of(const Scene& scene, u64 record)
    {
        const auto* site = Construction::Find(scene);
        const auto* found = site ? FindRecord(*site, record) : nullptr;
        return found ? Of(scene, *found) : std::string{};
    }

    std::string Of(const Scene& scene, const PisteNetwork::NamedPiste& piste)
    {
        const auto* names = FindIn<const Component>(scene);
        const auto* site = names && !names->Given.IsEmpty() ? Construction::Find(scene) : nullptr;
        if (site)
        {
            const auto record = std::ranges::find_if(site->Records, [&](const Record& row)
                                                     { return row.Present && row.Trail.Piste != 0 && row.Trail.Piste == piste.Key; });
            if (record != site->Records.end())
            {
                if (const auto given = GivenIn(*names, record->Id); !given.empty())
                    return std::string(given);
            }
        }
        return piste.Name.IsEmpty() ? std::format("Run {}", piste.Key) : std::string(piste.Name.ToView());
    }

    u64 NextUndo(const Scene& scene, u64 selected)
    {
        const auto* names = FindIn<const Component>(scene);
        const auto* site = Construction::Find(scene);
        const i32 at = names && site && (selected == 0 || FindPresent(scene, selected)) ? LastUndo(scene, *names, selected) : -1;
        if (at < 0)
            return 0;
        // What the construction site would undo instead goes first if it came after the renaming.
        const u64 built = selected == 0 ? Construction::NextUndoable(scene) : Construction::IsUndoable(scene, selected) ? selected
                                                                                                                        : 0;
        const Change& change = names->Undo[at];
        return built != 0 && StampOf(*names, built) > change.At ? 0 : change.Record;
    }

    u64 NextRedo(const Scene& scene)
    {
        const auto* names = FindIn<const Component>(scene);
        const auto* site = Construction::Find(scene);
        const i32 at = names && site ? LastRedo(scene, *names) : -1;
        if (at < 0)
            return 0;
        // What was taken back after it returns first.
        const Change& change = names->Redo[at];
        return !site->Redo.IsEmpty() && StampOf(*names, site->Redo.Last()) > change.At ? 0 : change.Record;
    }

    u64 Revision(const Scene& scene)
    {
        const auto* names = FindIn<const Component>(scene);
        return names ? names->Revision : 0;
    }

    void Forget(Scene& scene, u64 record)
    {
        auto* names = FindIn<Component>(scene);
        if (!names)
            return;
        const auto ofIt = [&](const Change& change)
        { return change.Record == record; };
        names->Undo.RemoveAll(ofIt);
        names->Redo.RemoveAll(ofIt);
        Give(*names, record, {});
    }

    void Follow(Scene& scene, u64 record)
    {
        auto* names = FindIn<Component>(scene);
        if (!names)
            return; // the first renaming is newer than all of it
        const auto it = std::ranges::find(names->Site, record, &SiteStamp::Record);
        if (it != names->Site.end())
            it->At = ++names->Steps;
        else
            names->Site.Add({ record, ++names->Steps });
    }

    void DropRedo(Scene& scene)
    {
        if (auto* names = FindIn<Component>(scene))
            names->Redo.Reset();
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddCommand<RenameCommand>(std::string(kRenameCommand), &Validate, &Apply);
        registry.AddCommand<HistoryCommand>(std::string(kUndoCommand), &ValidateUndo, &ApplyUndo);
        registry.AddCommand<HistoryCommand>(std::string(kRedoCommand), &ValidateRedo, &ApplyRedo);
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Names_GetRevision", reinterpret_cast<const void*>(&ScriptRevision));
        registry.AddScriptBinding("Kestrel.InternalCalls::Names_GetGiven", reinterpret_cast<const void*>(&ScriptGiven));
        registry.AddScriptBinding("Kestrel.InternalCalls::Names_GetCanUndo", reinterpret_cast<const void*>(&ScriptCanUndo));
        registry.AddScriptBinding("Kestrel.InternalCalls::Names_GetUndo", reinterpret_cast<const void*>(&ScriptNextUndo));
        registry.AddScriptBinding("Kestrel.InternalCalls::Names_GetRedo", reinterpret_cast<const void*>(&ScriptNextRedo));
#endif
    }
} // namespace Kestrel::Names
