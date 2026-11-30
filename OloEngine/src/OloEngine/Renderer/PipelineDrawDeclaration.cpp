#include "OloEnginePCH.h"
#include "OloEngine/Renderer/PipelineDrawDeclaration.h"

#include "OloEngine/Renderer/RenderGraphDeclarationKey.h"
#include "OloEngine/Renderer/Shader.h"

namespace OloEngine
{
    namespace
    {
        [[nodiscard]] const char* FormatName(const FramebufferTextureFormat format)
        {
            switch (format)
            {
                case FramebufferTextureFormat::None:
                    return "-";
                case FramebufferTextureFormat::RGBA8:
                    return "RGBA8";
                case FramebufferTextureFormat::RGBA16F:
                    return "RGBA16F";
                case FramebufferTextureFormat::RGBA32F:
                    return "RGBA32F";
                case FramebufferTextureFormat::RGB16F:
                    return "RGB16F";
                case FramebufferTextureFormat::RGB32F:
                    return "RGB32F";
                case FramebufferTextureFormat::RG16F:
                    return "RG16F";
                case FramebufferTextureFormat::RG32F:
                    return "RG32F";
                case FramebufferTextureFormat::R32F:
                    return "R32F";
                case FramebufferTextureFormat::RED_INTEGER:
                    return "R32I";
                case FramebufferTextureFormat::DEPTH24STENCIL8:
                    return "D24S8";
                case FramebufferTextureFormat::DEPTH_COMPONENT32F:
                    return "D32F";
            }
            return "?";
        }
    } // namespace

    std::string DrawTargetSignature::Describe() const
    {
        std::string text;
        if (Backbuffer)
        {
            text = "backbuffer";
        }
        else
        {
            for (u32 i = 0; i < ColorCount && i < kMaxColorAttachments; ++i)
            {
                if (i > 0)
                    text += ',';
                text += ColorTextures[i].IsValid() ? "texture" : FormatName(ColorFormats[i]);
            }
            if (ColorCount == 0)
                text = "no colour";
        }
        if (DepthTexture.IsValid())
            text += "|depth of a texture layer";
        else if (DepthFormat != FramebufferTextureFormat::None)
            text += std::string("|") + FormatName(DepthFormat);
        text += " x" + std::to_string(Samples);
        return text;
    }

    const char* ToString(const DrawContentLane lane)
    {
        switch (lane)
        {
            case DrawContentLane::None:
                return "none";
            case DrawContentLane::Geometry:
                return "Geometry";
            case DrawContentLane::ForwardOverlay:
                return "ForwardOverlay";
            case DrawContentLane::Foliage:
                return "Foliage";
            case DrawContentLane::Water:
                return "Water";
            case DrawContentLane::Decal:
                return "Decal";
            case DrawContentLane::GPUOcclusion:
                return "GPUOcclusion";
            case DrawContentLane::DebugOverlay:
                return "DebugOverlay";
            case DrawContentLane::ShadowCaster:
                return "ShadowCaster";
        }
        return "several lanes";
    }

    u64 HashDrawDeclarations(const std::span<const PipelineDrawDeclaration> draws)
    {
        RGDeclarationKey key;
        key.Add(static_cast<u64>(draws.size()));
        for (const PipelineDrawDeclaration& draw : draws)
        {
            // The program by identity: a shader rebuilt in place keeps its
            // handle, a different shader of the same name does not.
            key.Add(draw.Program ? draw.Program->GetRHIHandle() : RHI::ResourceHandle{});
            key.Add(draw.Lane);
            key.Add(draw.Content);
            key.Add(draw.PatchControlPoints);
            const DrawTargetSignature& targets = draw.Targets;
            key.Add(targets.Backbuffer);
            key.Add(targets.ColorCount);
            for (u32 i = 0; i < targets.ColorCount && i < DrawTargetSignature::kMaxColorAttachments; ++i)
            {
                key.Add(static_cast<u32>(targets.ColorFormats[i]));
                key.Add(targets.ColorTextures[i]);
            }
            key.Add(static_cast<u32>(targets.DepthFormat));
            key.Add(targets.DepthTexture);
            key.Add(targets.Samples);
        }
        return key.Get();
    }
} // namespace OloEngine
