#pragma once

// The programs a scene's renderer-owned content draws with, noted before the
// scene's first frame (issue #1886).
//
// A material's program is noted when its mesh is submitted, and the per-mesh
// gate of #1651 holds a mesh back while that compiles. Terrain, voxel terrain,
// foliage and water have no such gate: their programs used to be noted by the
// first frame that drew them, which then waited for the compile on the draw
// thread. Noting them here, when a scene is opened, requests their pipelines
// against the lanes the frame graph has declared, so the workers compile them
// while the packaged runtime's scene pipeline gate (ScenePipelineGate.h) keeps
// the loading screen or the previous scene up.
//
// Each program is chosen by the same Renderer3D::Select*Route the draw makes,
// under the renderer settings in force: open the scene's render settings
// (SceneTransition::ApplySceneRenderSettings) before calling this.

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Ref.h"

namespace OloEngine
{
    class Scene;
    class Shader;

    // Note every renderer-owned program `scene` draws with and return them,
    // each once. Empty without a 3D renderer, or for a scene with none of
    // that content.
    [[nodiscard]] TArray<Ref<Shader>> NoteScenePipelineContent(const Scene& scene);
} // namespace OloEngine
