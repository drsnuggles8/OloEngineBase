#include "OloEnginePCH.h"

#include "Kestrel/Playtest/HiddenInterface.h"

#include "Kestrel/Picture/PictureMode.h"
#include "Kestrel/Presentation/PisteMarks.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <cmath>
#include <optional>
#include <utility>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        // Picture mode hides the interface too: what the scripts do then is the same.
        bool ScriptIsHidden()
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            const auto* shown = scene ? scene->GetPresentationOverride() : nullptr;
            return shown && shown->HideUI;
        }
#endif
    } // namespace

    void HiddenInterface::Register([[maybe_unused]] GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Interface_GetHidden", reinterpret_cast<const void*>(&ScriptIsHidden));
#endif
    }

    ScenePresentationOverride HiddenInterface::Look()
    {
        ScenePresentationOverride look;
        look.OwnView = false;
        look.HideUI = true;
        for (const std::string_view name : Picture::WorkingMarks())
            look.HiddenEntities.Add(FString(name));
        look.HiddenEntities.Add(FString(PisteMarks::kMarkName));
        return look;
    }

    HiddenInterface::~HiddenInterface()
    {
        Show();
    }

    bool HiddenInterface::Hide(Scene& running, const u32 savesEnded)
    {
        const auto* shown = running.GetPresentationOverride();
        if (IsActive() || (shown && shown->HideUI))
            return false;
        // A view that follows somebody (FollowCamera) goes on.
        ScenePresentationOverride look = shown ? *shown : Look();
        look.HideUI = true;
        look.HiddenEntities = Look().HiddenEntities;
        if (!running.SetPresentationOverride(std::move(look)))
            return false;
        m_Scene = Ref<Scene>(&running);
        // A key pressed before belongs to what was shown then: an Esc the HUD no longer takes would
        // open the pause menu.
        Input::DiscardPendingKeyPresses();
        m_SavesEnded = savesEnded;
        // A stop of a moment ago is news still.
        m_StopIsKnown = HasStoppedByItself(running) && m_StoppedFor >= kStopSeconds;
        m_StoppedFor = 0.0f;
        m_CameBack = false;
        UpdatePointer();
        OLO_INFO("[Interface] Hidden");
        return true;
    }

    void HiddenInterface::Show()
    {
        if (!IsActive())
            return;
        std::optional<ScenePresentationOverride> look;
        if (const auto* shown = m_Scene->GetPresentationOverride(); shown && shown->OwnView)
        {
            look = *shown;
            look->HideUI = false;
            look->HiddenEntities.Reset();
        }
        (void)m_Scene->SetPresentationOverride(std::move(look));
        // And one pressed while nobody saw what it does, the Esc that brings it back included, means
        // nothing to the HUD, a tool or the pause menu.
        Input::DiscardPendingKeyPresses();
        SceneEnded();
        m_CameBack = true;
        OLO_INFO("[Interface] Shown again");
    }

    void HiddenInterface::SceneEnded()
    {
        if (!IsActive())
            return;
        m_Scene.Reset();
        m_StoppedFor = 0.0f;
        // Said once, also when the player did not wait for its end.
        m_HintLeft = 0.0f;
        UpdatePointer();
    }

    bool HiddenInterface::HasStoppedByItself(const Scene& scene)
    {
        const auto* clock = Clock::Find(scene);
        if (!clock || clock->Pacing.Advancing || clock->Pacing.Speed != 0)
            return false;
        const auto reason = clock->Pacing.LastStop.Reason;
        return reason != ClockStopReason::None && reason != ClockStopReason::Cancelled;
    }

    void HiddenInterface::Frame(const Scene& running, const f32 seconds, const Saves& saves)
    {
        const f32 passed = std::isfinite(seconds) && seconds > 0.0f ? seconds : 0.0f;
        const bool stopped = HasStoppedByItself(running);
        if (IsActive())
        {
            m_HintLeft = m_HintLeft > passed ? m_HintLeft - passed : 0.0f;

            const bool saveFailed = saves.Ended != m_SavesEnded && saves.Failed;
            m_SavesEnded = saves.Ended;
            m_StopIsKnown = m_StopIsKnown && stopped;
            m_StoppedFor = stopped && !m_StopIsKnown ? m_StoppedFor + passed : 0.0f;
            if (saveFailed || m_StoppedFor >= kStopSeconds)
            {
                OLO_INFO("[Interface] {}", saveFailed ? "A save failed" : "The clock stopped by itself");
                Show();
            }
        }
        else
            m_StoppedFor = stopped ? m_StoppedFor + passed : 0.0f;
        UpdatePointer();
    }

    bool HiddenInterface::KeyPressed(const KeyCode key)
    {
        if (!IsActive())
            return false;
        switch (key)
        {
            case Key::F10:
            case Key::Escape:
                Show();
                return true;
            case Key::F5:
                return false;
            case Key::F8:
            case Key::F9:
                // The feedback form and picture mode begin from the game as it was.
                Show();
                return false;
            default:
                return true;
        }
    }

    std::string_view HiddenInterface::Hint() const
    {
        return IsActive() && m_HintLeft > 0.0f ? "F10 or Esc brings everything back" : std::string_view{};
    }

    void HiddenInterface::UpdatePointer()
    {
        // While the camera turns it holds the pointer, and gives it back as it took it.
        if ((!IsActive() && !m_PointerHidden) || Input::IsPointerHeld())
            return;
        const CursorMode wanted = IsActive() ? CursorMode::Hidden : CursorMode::Normal;
        // Asked, not remembered: whatever else changed it, the next frame puts it right.
        if (Input::GetCursorMode() != wanted)
            Input::SetCursorMode(wanted);
        m_PointerHidden = IsActive();
    }
} // namespace Kestrel
