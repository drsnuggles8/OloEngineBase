#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RHI/RHIResources.h"

#include <glad/gl.h>

// GL sampler objects: how one is made, and which one sits on each texture unit.
//
// On the slot path a texture is sampled with its OBJECT's parameters, and that stays the rule.
// The exception is a material map (issue #2168): its anisotropy is a quality setting that changes
// while the game runs, and the same texture may also be drawn by the UI. It cannot live on the
// texture object either, because a texture a bindless handle was minted for is immutable. So the
// bind puts a sampler object on the unit, which overrides the texture's own state there.
//
// A sampler left on a unit silently overrides EVERY later texture on it. Two rules keep that
// from happening:
//   * the engine binds texture units only through BindTextureUnit / BindTextureUnitSampled, which
//     replace or clear the unit's sampler together with its texture;
//   * the renderer calls ReleaseUnits() at the end of a view, so code that binds with raw GL
//     (a test, a debugger, ImGui) starts from units without samplers.
//
// Render thread only, like every GL call.
namespace OloEngine::OpenGLSamplers
{
    // A new sampler object with `sampler`'s state, owned by the caller. `depthCompare` false turns
    // comparison off whatever the desc says. The anisotropy is clamped to the device's limit.
    [[nodiscard]] GLuint Create(const RHI::SamplerDesc& sampler, bool depthCompare);

    // Bind a texture to a unit that samples with the texture object's own state.
    void BindTextureUnit(u32 unit, GLuint texture);

    // Bind a texture to a unit that samples with `sampler`. The objects are cached by value, so
    // the count is bounded by the distinct states asked for, not by the binds.
    void BindTextureUnitSampled(u32 unit, GLuint texture, const RHI::SamplerDesc& sampler);

    // The sampler this record says is on a unit, 0 for none. For code that saves and restores
    // units around a third-party library.
    [[nodiscard]] GLuint SamplerOnUnit(u32 unit);

    // Take every sampler off its unit. The cached objects stay.
    void ReleaseUnits();

    // ReleaseUnits, then delete the cached objects. The context must be current.
    void Shutdown();

    // Cached sampler objects alive now (tests).
    [[nodiscard]] u32 ObjectCount();
} // namespace OloEngine::OpenGLSamplers
