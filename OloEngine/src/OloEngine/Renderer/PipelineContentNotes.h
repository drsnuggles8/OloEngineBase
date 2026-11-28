#pragma once

// PipelineContentNotes: tells the backend which shaders content submits to
// which render-stream lanes (issue #1669), at the cost of one thread-local
// compare per submitted draw.
//
// A shader chosen by content (a material's own shader, a shader graph, the
// engine's PBR / terrain / foliage / water programs) cannot be declared by a
// pass: the pass does not know which shaders the scene holds. The pass
// declares the LANE and its targets (RGBuilder::DeclareContentDraws); the
// submission path calls Note() with the shader and the lane; the backend
// requests the shader against every declared target of that lane.
//
// Called for EVERY draw submitted to a render stream, from the render thread
// and from the parallel-submission workers, so the common case must not take a
// lock: a draw whose (shader, lanes, patch size) equals the calling thread's
// previous one returns after a compare. Anything else looks the triple up in a
// process-wide set under a shared lock; only a triple never seen in this
// backend epoch reaches RenderCommand::NoteContentShader.
//
// On a backend without pipeline objects (OpenGL) the epoch is 0 and Note()
// returns at once.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/PipelineDrawDeclaration.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"

namespace OloEngine::PipelineContentNotes
{
    // `patchControlPoints` is the patch size the draw records (0 for a shader
    // without tessellation stages).
    void Note(DrawContentLane lanes, RHI::ResourceHandle shader, u32 patchControlPoints = 0);

    // How many distinct (shader, lanes, patch size) triples were handed to the
    // backend in the current epoch. For tests.
    [[nodiscard]] u64 GetNotedCount();
} // namespace OloEngine::PipelineContentNotes
