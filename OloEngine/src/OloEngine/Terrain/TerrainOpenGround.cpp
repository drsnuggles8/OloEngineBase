#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainOpenGround.h"

#include <stb_image/stb_image.h>
#include <array>
#include <memory>

namespace OloEngine
{
    Ref<Texture2DArray> TerrainOpenGround::LoadDetail(const std::filesystem::path& fields, const std::filesystem::path& slopes)
    {
        OLO_PROFILE_FUNCTION();

        struct Free
        {
            void operator()(stbi_uc* pixels) const
            {
                stbi_image_free(pixels);
            }
        };
        std::array<std::unique_ptr<stbi_uc, Free>, 2> images;
        i32 side = 0;
        for (u32 layer = 0; layer < 2; ++layer)
        {
            const auto file = (layer == 0 ? fields : slopes).string();
            stbi_set_flip_vertically_on_load_thread(0);
            i32 width = 0, height = 0, channels = 0;
            images[layer].reset(stbi_load(file.c_str(), &width, &height, &channels, 4));
            if (!images[layer])
            {
                OLO_CORE_ERROR("TerrainOpenGround: '{}' did not load: {}", file, stbi_failure_reason());
                return nullptr;
            }
            if (width != height || width < 2 || channels != 4 || (layer == 1 && width != side))
            {
                OLO_CORE_ERROR("TerrainOpenGround: '{}' is {}x{} with {} channels; both images must be square, of one size, with 4", file, width,
                               height, channels);
                return nullptr;
            }
            side = width;
        }

        Texture2DArraySpecification spec;
        spec.Width = static_cast<u32>(side);
        spec.Height = static_cast<u32>(side);
        spec.Layers = 2;
        spec.Format = Texture2DArrayFormat::RGBA8;
        spec.GenerateMipmaps = true;
        spec.RepeatWrap = true;
        // Slopes are seen from the side more often than not.
        spec.MaxAnisotropy = 8.0f;
        auto texture = Texture2DArray::Create(spec);
        if (!texture || !texture->GetRHIHandle().IsValid())
        {
            OLO_CORE_ERROR("TerrainOpenGround: no texture of 2 x {0}x{0}", side);
            return nullptr;
        }
        for (u32 layer = 0; layer < 2; ++layer)
            texture->SetLayerData(layer, images[layer].get(), spec.Width, spec.Height);
        texture->GenerateMipmaps();
        return texture;
    }
} // namespace OloEngine
