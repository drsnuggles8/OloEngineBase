#pragma once

// The inspector for a native game module's components (issue #1731).
//
// Every engine component has a hand-written DrawComponent<T> block in
// SceneHierarchyPanel.cpp. A game module's component types are not visible to the
// editor, so they are drawn from data instead: the field table OloHeaderTool
// generated from the module's headers (GameComponentInfo::Fields). An authored
// field is editable, with the same bounds the scene loader applies; a runtime
// field is shown read-only, so the effect of the module's systems is visible in
// Play; a field of a shape the generic drawer does not know is listed as such
// rather than hidden.

#include "OloEngine/Core/Ref.h"
#include "OloEngine/Scene/Entity.h"

namespace OloEngine
{
    class CommandHistory;
    class Scene;

    namespace GameModuleInspector
    {
        // Once per frame, before any DrawComponents: finishes (pushes the undo step
        // for) an edit whose field stopped being drawn while it was active, because
        // the selection changed or the drawer closed.
        void FinishPendingEdit();

        // Drops a pending edit without recording it (the panel and its history are
        // being torn down): the slot must not keep the scene alive past the renderer.
        void DiscardPendingEdit();

        // Records the pending edit now, even if its widget is still active (the
        // user pressed Ctrl+N mid-drag): called before a dirty check and before the
        // scene and its history are replaced, so the edit is neither lost from the
        // unsaved-changes prompt nor pushed onto the next scene's history.
        void SettlePendingEdit();

        // Draws every component of the ACTIVE game module that `entity` carries.
        // Nothing when no module is active. `history` may be null (no undo).
        void DrawComponents(Entity entity, const Ref<Scene>& scene, CommandHistory* history);

        // Menu items for the active module's components `entity` lacks, for the Add
        // Component popup. Returns true when one was added (the caller closes the popup).
        bool DrawAddComponentEntries(Entity entity, const Ref<Scene>& scene, CommandHistory* history);
    } // namespace GameModuleInspector
} // namespace OloEngine
