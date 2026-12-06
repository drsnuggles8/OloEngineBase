#pragma once

// Process-wide state of the native game module (issue #1731): which module this
// binary was LINKED with, and whether the open project made it ACTIVE.
//
// The two are different on purpose. One binary opens either project (ADR 0027
// §1): an editor built with the Kestrel module still opens SandboxProject, and
// there the module must contribute nothing: no Add Component entries, no
// serializer blocks, no systems. So every engine touch-point asks for the ACTIVE
// module, which is non-null only while the open project's `.oloproj` names the
// linked module in `GameModule:`.
//
// The other direction is the refusal: a project that names a module this binary
// was not linked with cannot be opened at all (Project::Load fails with an error
// naming the module). Loading it anyway would read scenes whose game components
// the binary cannot see, and drop them on the next save.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Project/GameModule/GameModule.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    class SystemScheduler;

    class GameModuleHost
    {
      public:
        using RegisterFn = void (*)(GameModuleRegistry&);

        // ── Start-up ────────────────────────────────────────────────────────
        // Each app calls OLO_REGISTER_LINKED_GAME_MODULE() (GameModuleLink.h) first
        // thing in CreateApplication, which lands in one of these two.

        // Runs `registerFn` against a fresh registry named `moduleName` and installs
        // it as the linked module. Returns false, and installs nothing, when the
        // registration recorded an error, when its systems do not fit the engine's
        // gameplay schedule (an unknown After/Before target, a clashing name, a
        // cycle), when a module is already linked, or when the gameplay schedule
        // was already built (its systems could no longer be added). Every failure
        // is logged as an error naming the module.
        static bool RegisterLinkedModule(std::string_view moduleName, RegisterFn registerFn);

        // The binary was configured without a game project. Exists so the start-up
        // log says so, once. Returns false (nothing was registered), so the
        // OLO_REGISTER_LINKED_GAME_MODULE() expression has one type either way.
        static bool RegisterNoLinkedModule();

        // ── Linked ──────────────────────────────────────────────────────────
        [[nodiscard]] static const GameModuleRegistry* GetLinked();
        // Empty when no module is linked.
        [[nodiscard]] static std::string_view GetLinkedName();

        // ── Active ──────────────────────────────────────────────────────────
        // Whether a project that asks for `requiredModule` can be opened by this
        // binary. An empty name is always satisfiable. On false, `outReason` (when
        // given) is a full sentence naming the required module and what the binary
        // has instead.
        [[nodiscard]] static bool CanSatisfy(std::string_view requiredModule, std::string* outReason = nullptr);

        // Called by Project whenever the active project changes. An empty name, or
        // one the binary cannot satisfy, deactivates. Bumps the generation when the
        // answer of GetActive() changes.
        static void SetRequiredModule(std::string_view requiredModule);

        // The linked module, when the open project names it; nullptr otherwise.
        [[nodiscard]] static const GameModuleRegistry* GetActive();
        [[nodiscard]] static bool IsActive()
        {
            return GetActive() != nullptr;
        }
        // The active module's name, or empty.
        [[nodiscard]] static std::string_view GetActiveName();

        // The active module's state digest of `scene` (GameStateDigest). Empty
        // when no module is active or the active one registered no digest; then
        // `outReason` (when given) says which, as a full sentence.
        [[nodiscard]] static std::optional<GameStateDigest> ComputeActiveStateDigest(const Scene& scene,
                                                                                     std::string* outReason = nullptr);

        // The active module's components; empty when none is active.
        [[nodiscard]] static std::span<const GameComponentInfo> GetActiveComponents();
        [[nodiscard]] static const GameComponentInfo* FindActiveComponent(std::string_view name);

        // Changes whenever GetActive() starts returning something else. Caches
        // built from the active module (the editor's component lists, the C# type
        // map) rebuild when this moves.
        [[nodiscard]] static u64 GetGeneration();

        // ── Gameplay schedule ───────────────────────────────────────────────
        // Adds the linked module's systems to `scheduler`, each wrapped so it runs
        // only while that module is the active one.
        static void AppendSystems(SystemScheduler& scheduler);

        // Called once by Scene::GetGameplayScheduler, just before it builds the
        // process-wide schedule: adds the systems of the module registered at
        // start-up, after which a module registered later is refused
        // (RegisterLinkedModule), because the schedule is frozen. A module a test
        // installed with ScopedModuleForTesting is never added (it would outlive
        // its test there), and it does not keep the start-up module out.
        static void AppendSystemsToGlobalSchedule(SystemScheduler& scheduler);

        // ── Tests ───────────────────────────────────────────────────────────
        // Installs a module for the lifetime of the object, with its project
        // requirement satisfied (so it is ACTIVE), and restores the previous
        // linked/active state on destruction. For OloEngine-Tests, which is never
        // linked with a real game module: it lets the engine seams be tested with a
        // module the test defines. It does not touch the process-wide gameplay
        // schedule; test systems run through a private SystemScheduler and
        // AppendSystems.
        class ScopedModuleForTesting
        {
          public:
            ScopedModuleForTesting(std::string_view moduleName, RegisterFn registerFn);
            ~ScopedModuleForTesting();
            ScopedModuleForTesting(const ScopedModuleForTesting&) = delete;
            ScopedModuleForTesting& operator=(const ScopedModuleForTesting&) = delete;

            // False when the registration recorded errors; nothing was installed.
            [[nodiscard]] bool IsInstalled() const
            {
                return m_Installed;
            }

          private:
            struct SavedState;
            SavedState* m_Saved = nullptr;
            bool m_Installed = false;
        };
    };
} // namespace OloEngine
