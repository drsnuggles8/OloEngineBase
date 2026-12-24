#include "OloEnginePCH.h"
#include "Platform/OpenGL/OpenGLSamplers.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "Platform/OpenGL/OpenGLRHIConversions.h"

#include <algorithm>
#include <array>

namespace OloEngine::OpenGLSamplers
{
    namespace
    {
        struct CachedSampler
        {
            RHI::SamplerDesc Desc;
            GLuint Object = 0;
        };

        struct State
        {
            TArray<CachedSampler> Cache;
            std::array<GLuint, ShaderBindingLayout::MAX_ENGINE_TEXTURE_SLOTS> OnUnit{};
        };

        State& Get()
        {
            static State s_State;
            return s_State;
        }

        void SetUnitSampler(u32 unit, GLuint sampler)
        {
            auto& onUnit = Get().OnUnit;
            if (unit >= onUnit.size() || onUnit[unit] == sampler)
                return;
            glBindSampler(unit, sampler);
            onUnit[unit] = sampler;
        }
    } // namespace

    GLuint Create(const RHI::SamplerDesc& sampler, const bool depthCompare)
    {
        GLuint object = 0u;
        glCreateSamplers(1, &object);

        glSamplerParameteri(object, GL_TEXTURE_MIN_FILTER,
                            static_cast<GLint>(Utils::ToGLMinFilter(sampler.MinFilter, sampler.LinearMipFilter)));
        glSamplerParameteri(object, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(Utils::ToGL(sampler.MagFilter)));
        glSamplerParameteri(object, GL_TEXTURE_WRAP_S, static_cast<GLint>(Utils::ToGL(sampler.AddressU)));
        glSamplerParameteri(object, GL_TEXTURE_WRAP_T, static_cast<GLint>(Utils::ToGL(sampler.AddressV)));
        glSamplerParameteri(object, GL_TEXTURE_WRAP_R, static_cast<GLint>(Utils::ToGL(sampler.AddressW)));
        if (sampler.MaxAnisotropy > 1.0f)
        {
            GLfloat deviceMax = 1.0f;
            glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &deviceMax);
            glSamplerParameterf(object, GL_TEXTURE_MAX_ANISOTROPY,
                                std::clamp(sampler.MaxAnisotropy, 1.0f, std::max(deviceMax, 1.0f)));
        }

        // A SAMPLER OBJECT DOES NOT INHERIT THE TEXTURE'S BORDER COLOUR. Once a
        // sampler object is in play it supplies the whole sampling state, and its
        // border defaults to transparent black — while the engine's depth arrays
        // set an opaque WHITE border so a lookup outside a cascade reads as "lit".
        // Without this the wrap mode would be reproduced and the border would not,
        // darkening exactly the pixels beyond the shadow map's edge.
        if (sampler.AddressU == RHI::AddressMode::ClampToBorder ||
            sampler.AddressV == RHI::AddressMode::ClampToBorder ||
            sampler.AddressW == RHI::AddressMode::ClampToBorder)
        {
            constexpr std::array<GLfloat, 4> kTransparentBlack{ 0.0f, 0.0f, 0.0f, 0.0f };
            constexpr std::array<GLfloat, 4> kOpaqueBlack{ 0.0f, 0.0f, 0.0f, 1.0f };
            constexpr std::array<GLfloat, 4> kOpaqueWhite{ 1.0f, 1.0f, 1.0f, 1.0f };

            const std::array<GLfloat, 4>& border = (sampler.Border == RHI::BorderColor::OpaqueWhite)   ? kOpaqueWhite
                                                   : (sampler.Border == RHI::BorderColor::OpaqueBlack) ? kOpaqueBlack
                                                                                                       : kTransparentBlack;
            glSamplerParameterfv(object, GL_TEXTURE_BORDER_COLOR, border.data());
        }

        // The compare mode is what makes one depth array reachable as two views.
        // `ViewDesc::DepthCompare == false` forces it off regardless of the
        // sampler's own CompareOp, because that is the neutral model's way of
        // spelling "give me the raw depth" — the PCSS blocker search's need,
        // which today costs a whole second GL texture object.
        if (depthCompare && sampler.Compare != RHI::CompareOp::Never)
        {
            glSamplerParameteri(object, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
            glSamplerParameteri(object, GL_TEXTURE_COMPARE_FUNC, static_cast<GLint>(Utils::ToGL(sampler.Compare)));
        }
        else
        {
            glSamplerParameteri(object, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        }
        return object;
    }

    void BindTextureUnit(const u32 unit, const GLuint texture)
    {
        glBindTextureUnit(unit, texture);
        SetUnitSampler(unit, 0u);
    }

    void BindTextureUnitSampled(const u32 unit, const GLuint texture, const RHI::SamplerDesc& sampler)
    {
        auto& state = Get();
        // Past the engine's slots there is no record to clear the unit from later.
        if (unit >= state.OnUnit.size())
        {
            OLO_CORE_ERROR("OpenGLSamplers: texture unit {} is outside the engine's {} slots; bound without its sampler",
                           unit, state.OnUnit.size());
            glBindTextureUnit(unit, texture);
            return;
        }

        GLuint object = 0;
        for (const CachedSampler& cached : state.Cache)
        {
            if (cached.Desc == sampler)
            {
                object = cached.Object;
                break;
            }
        }
        if (object == 0u)
        {
            object = Create(sampler, false);
            state.Cache.Add(CachedSampler{ .Desc = sampler, .Object = object });
        }
        glBindTextureUnit(unit, texture);
        SetUnitSampler(unit, object);
    }

    GLuint SamplerOnUnit(const u32 unit)
    {
        const auto& onUnit = Get().OnUnit;
        return unit < onUnit.size() ? onUnit[unit] : 0u;
    }

    void ReleaseUnits()
    {
        for (u32 unit = 0; unit < static_cast<u32>(Get().OnUnit.size()); ++unit)
            SetUnitSampler(unit, 0u);
    }

    void Shutdown()
    {
        ReleaseUnits();
        auto& cache = Get().Cache;
        for (const CachedSampler& cached : cache)
            glDeleteSamplers(1, &cached.Object);
        cache.Reset();
    }

    u32 ObjectCount()
    {
        return static_cast<u32>(Get().Cache.Num());
    }
} // namespace OloEngine::OpenGLSamplers
