#pragma once

#include "OloEngine/Core/Base.h"
#include <glad/gl.h>
#include <array>
#include <vector>

namespace OloEngine::Tests
{
    // Construct before GLStateGuard so indexed state is restored last.
    struct ScopedIndexedGLState
    {
        struct BlendSlot
        {
            GLboolean Enabled;
            std::array<GLint, 6> Values;
            std::array<GLboolean, 4> Mask;
        };
        const std::array<u32, 6> BlendNames{ GL_BLEND_SRC_RGB, GL_BLEND_DST_RGB, GL_BLEND_SRC_ALPHA, GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA };
        std::vector<BlendSlot> BlendSlots;
        struct ViewportSlot
        {
            GLboolean ScissorEnabled;
            std::array<GLfloat, 4> Viewport;
            std::array<GLint, 4> Scissor;
        };
        std::vector<ViewportSlot> ViewportSlots;
        ScopedIndexedGLState()
        {
            GLint drawBuffers = 0;
            GLint viewports = 0;
            glGetIntegerv(GL_MAX_DRAW_BUFFERS, &drawBuffers);
            glGetIntegerv(GL_MAX_VIEWPORTS, &viewports);
            BlendSlots.resize(static_cast<sizet>(drawBuffers));
            ViewportSlots.resize(static_cast<sizet>(viewports));
            for (u32 slot = 0; slot < BlendSlots.size(); ++slot)
            {
                auto& state = BlendSlots[slot];
                state.Enabled = glIsEnabledi(GL_BLEND, slot);
                glGetBooleani_v(GL_COLOR_WRITEMASK, slot, state.Mask.data());
                for (sizet field = 0; field < BlendNames.size(); ++field)
                {
                    glGetIntegeri_v(BlendNames[field], slot, &state.Values[field]);
                }
            }
            for (u32 slot = 0; slot < ViewportSlots.size(); ++slot)
            {
                auto& state = ViewportSlots[slot];
                state.ScissorEnabled = glIsEnabledi(GL_SCISSOR_TEST, slot);
                glGetFloati_v(GL_VIEWPORT, slot, state.Viewport.data());
                glGetIntegeri_v(GL_SCISSOR_BOX, slot, state.Scissor.data());
            }
        }

        ~ScopedIndexedGLState()
        {
            // GLStateGuard's global blend restore writes every indexed
            // slot. Restore those independent slots after the core guard.
            for (u32 slot = 0; slot < BlendSlots.size(); ++slot)
            {
                const auto& state = BlendSlots[slot];
                if (state.Enabled)
                    glEnablei(GL_BLEND, slot);
                else
                    glDisablei(GL_BLEND, slot);
                glBlendFuncSeparatei(slot, state.Values[0], state.Values[1], state.Values[2], state.Values[3]);
                glBlendEquationSeparatei(slot, state.Values[4], state.Values[5]);
                glColorMaski(slot, state.Mask[0], state.Mask[1], state.Mask[2], state.Mask[3]);
            }
            // Legacy viewport/scissor calls also write every indexed slot.
            for (u32 slot = 0; slot < ViewportSlots.size(); ++slot)
            {
                const auto& state = ViewportSlots[slot];
                glViewportIndexedfv(slot, state.Viewport.data());
                glScissorIndexedv(slot, state.Scissor.data());
                if (state.ScissorEnabled)
                    glEnablei(GL_SCISSOR_TEST, slot);
                else
                    glDisablei(GL_SCISSOR_TEST, slot);
            }
        }
    };
} // namespace OloEngine::Tests
