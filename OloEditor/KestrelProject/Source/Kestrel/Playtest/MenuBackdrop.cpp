#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuBackdrop.h"

#include "Kestrel/Playtest/MenuFiles.h"
#include "Kestrel/Playtest/StyledMenu.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Renderer/Texture.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace Kestrel::Menu
{
    using namespace OloEngine;

    namespace
    {
        // Evening.jpg's shape; the sizes below that say "picture pixels" are of this one.
        constexpr glm::vec2 kPicture{ 3840.0f, 2160.0f };
        // One way of the drift; it then goes back the same way.
        constexpr f64 kDriftSeconds = 90.0;
        // A chair takes a little over four minutes from station to station: slow enough to look
        // right from a kilometre away.
        constexpr f64 kRidesPerSecond = 0.004;

        // The two ropes in Evening.jpg, valley to top, in parts of the picture. The steps are equal on
        // the mountain, not in the picture, so a chair that moves evenly along them slows with distance.
        constexpr std::array kRopeUp{
            glm::vec2{ 0.7262f, 0.8809f }, glm::vec2{ 0.7338f, 0.8700f }, glm::vec2{ 0.7413f, 0.8573f }, glm::vec2{ 0.7487f, 0.8434f },
            glm::vec2{ 0.7560f, 0.8278f }, glm::vec2{ 0.7631f, 0.8142f }, glm::vec2{ 0.7701f, 0.7988f }, glm::vec2{ 0.7768f, 0.7870f },
            glm::vec2{ 0.7835f, 0.7735f }, glm::vec2{ 0.7900f, 0.7631f }, glm::vec2{ 0.7964f, 0.7510f }, glm::vec2{ 0.8026f, 0.7380f },
            glm::vec2{ 0.8089f, 0.7234f }, glm::vec2{ 0.8149f, 0.7110f }, glm::vec2{ 0.8209f, 0.6971f }, glm::vec2{ 0.8269f, 0.6808f },
            glm::vec2{ 0.8328f, 0.6630f }, glm::vec2{ 0.8385f, 0.6511f }, glm::vec2{ 0.8440f, 0.6376f }, glm::vec2{ 0.8494f, 0.6295f },
            glm::vec2{ 0.8546f, 0.6197f }, glm::vec2{ 0.8598f, 0.6110f }, glm::vec2{ 0.8649f, 0.6008f }, glm::vec2{ 0.8699f, 0.5917f },
            glm::vec2{ 0.8749f, 0.5810f }, glm::vec2{ 0.8797f, 0.5724f }, glm::vec2{ 0.8845f, 0.5622f }, glm::vec2{ 0.8891f, 0.5537f },
            glm::vec2{ 0.8938f, 0.5437f }, glm::vec2{ 0.8981f, 0.5390f }, glm::vec2{ 0.9025f, 0.5327f }, glm::vec2{ 0.9068f, 0.5259f },
            glm::vec2{ 0.9105f, 0.5188f }
        };
        constexpr std::array kRopeDown{
            glm::vec2{ 0.7278f, 0.8820f }, glm::vec2{ 0.7354f, 0.8710f }, glm::vec2{ 0.7429f, 0.8583f }, glm::vec2{ 0.7503f, 0.8444f },
            glm::vec2{ 0.7576f, 0.8288f }, glm::vec2{ 0.7647f, 0.8151f }, glm::vec2{ 0.7717f, 0.7997f }, glm::vec2{ 0.7784f, 0.7879f },
            glm::vec2{ 0.7851f, 0.7743f }, glm::vec2{ 0.7915f, 0.7639f }, glm::vec2{ 0.7979f, 0.7518f }, glm::vec2{ 0.8042f, 0.7387f },
            glm::vec2{ 0.8105f, 0.7240f }, glm::vec2{ 0.8165f, 0.7117f }, glm::vec2{ 0.8225f, 0.6977f }, glm::vec2{ 0.8285f, 0.6814f },
            glm::vec2{ 0.8344f, 0.6635f }, glm::vec2{ 0.8400f, 0.6516f }, glm::vec2{ 0.8456f, 0.6381f }, glm::vec2{ 0.8509f, 0.6299f },
            glm::vec2{ 0.8562f, 0.6202f }, glm::vec2{ 0.8613f, 0.6115f }, glm::vec2{ 0.8664f, 0.6012f }, glm::vec2{ 0.8714f, 0.5921f },
            glm::vec2{ 0.8764f, 0.5814f }, glm::vec2{ 0.8812f, 0.5727f }, glm::vec2{ 0.8860f, 0.5625f }, glm::vec2{ 0.8906f, 0.5540f },
            glm::vec2{ 0.8953f, 0.5441f }, glm::vec2{ 0.8996f, 0.5393f }, glm::vec2{ 0.9040f, 0.5330f }, glm::vec2{ 0.9083f, 0.5262f },
            glm::vec2{ 0.9120f, 0.5191f }
        };
        static_assert(kRopeUp.size() == kRopeDown.size());

        [[nodiscard]] f64 Fraction(const f64 value)
        {
            return value - std::floor(value);
        }

        // A fixed number from 0 to 1 for each flake and each of its properties.
        [[nodiscard]] f64 Chance(const u32 index, const u32 property)
        {
            u32 bits = index * 2'654'435'761u + property * 805'459'861u;
            bits ^= bits >> 15u;
            bits *= 2'246'822'519u;
            bits ^= bits >> 13u;
            bits *= 3'266'489'917u;
            bits ^= bits >> 16u;
            return static_cast<f64>(bits) / 4'294'967'296.0;
        }
    } // namespace

    Backdrop::Area Backdrop::PictureAt(const glm::vec2 screen, const f64 seconds)
    {
        // From 0 to 1 and back, without a jump in speed at either end.
        const f64 way = 0.5 - 0.5 * std::cos(glm::pi<f64>() * Fraction(seconds / (2.0 * kDriftSeconds)) * 2.0);
        const f32 at = static_cast<f32>(way);
        const f32 cover = std::max(screen.x / kPicture.x, screen.y / kPicture.y);
        const glm::vec2 size = kPicture * cover * (1.02f + 0.08f * at);
        // The point that stays: towards the resort at the right. Between 0 and 1 no edge can show.
        const glm::vec2 focus{ 0.62f + 0.10f * at, 0.60f + 0.08f * at };
        return { focus * (screen - size), size };
    }

    std::array<Backdrop::Chair, 2 * Backdrop::kChairsPerRope> Backdrop::ChairsAt(const f64 seconds)
    {
        std::array<Chair, 2 * kChairsPerRope> chairs;
        for (u32 i = 0; i < kChairsPerRope; ++i)
        {
            const f64 place = static_cast<f64>(i) / kChairsPerRope;
            for (const bool up : { true, false })
            {
                const auto& rope = up ? kRopeUp : kRopeDown;
                const f64 along = Fraction(place + (up ? 1.0 : -1.0) * seconds * kRidesPerSecond) * static_cast<f64>(rope.size() - 1);
                const auto from = std::min(static_cast<sizet>(along), rope.size() - 2);
                const f32 between = static_cast<f32>(along - static_cast<f64>(from));
                chairs[up ? i : kChairsPerRope + i] = { glm::mix(rope[from], rope[from + 1], between),
                                                        1.0f - 0.45f * static_cast<f32>(along / static_cast<f64>(rope.size() - 1)) };
            }
        }
        return chairs;
    }

    Backdrop::Flake Backdrop::FlakeAt(const u32 index, const f32 width, const f64 seconds)
    {
        // Few flakes are near the eye: large, fast and faint. Most are small points far away.
        const f64 close = std::pow(Chance(index, 0), 3.0);
        constexpr f64 beyond = 20.0; // Flakes come in and go out past the screen's edges.
        const f64 tall = 1080.0 + 2.0 * beyond;
        const f64 wide = std::max(static_cast<f64>(width), 1.0) + 2.0 * beyond;
        const f64 y = Fraction(Chance(index, 1) + (26.0 + 95.0 * close) * seconds / tall) * tall - beyond;
        const f64 sway = 14.0 * std::sin(0.6 * seconds + Chance(index, 2) * 2.0 * glm::pi<f64>());
        const f64 x = Fraction(Chance(index, 3) + (14.0 * (0.4 + close) * seconds + sway) / wide) * wide - beyond;
        Flake flake;
        flake.At = { static_cast<f32>(x), static_cast<f32>(y) };
        flake.Radius = static_cast<f32>(0.8 + 4.4 * close);
        flake.Alpha = static_cast<f32>((0.75 - 0.5 * close) * (0.5 + 0.5 * Chance(index, 4)));
        return flake;
    }

    bool Backdrop::Load()
    {
        const auto read = [](const std::string_view name) -> Ref<Texture2D>
        {
            const auto file = MenuFile(name);
            // Plain, not sRGB: the UI's colours are display-encoded, and so is what the picture holds.
            auto picture = file.empty() ? Ref<Texture2D>{} : Texture2D::Create(file.string());
            if (picture && picture->IsLoaded())
                return picture;
            OLO_CORE_ERROR("[Menu] The main menu's picture Assets/Menu/{} could not be loaded", name);
            return {};
        };
        m_Evening = read("Evening.jpg");
        m_Shade = read("Shade.png");
        return m_Evening && m_Shade;
    }

    void Backdrop::Draw(Ui& ui, const f64 seconds) const
    {
        const glm::vec2 screen = ui.Screen();
        if (screen.x <= 0.0f || screen.y <= 0.0f)
            return;
        ui.Shape({ 0.0f, 0.0f }, screen, { 0.075f, 0.105f, 0.150f, 1.0f }, 0.0f);
        if (m_Evening)
        {
            const Area picture = PictureAt(screen, seconds);
            ui.Picture(m_Evening, picture.Min, picture.Size);
            // The painted lift runs: each chair is a hanger and a seat, as small as it is in the picture.
            const f32 pixel = picture.Size.x / kPicture.x;
            constexpr glm::vec4 dark{ 0.050f, 0.062f, 0.078f, 1.0f };
            for (const auto& chair : ChairsAt(seconds))
            {
                const glm::vec2 at = picture.Min + chair.At * picture.Size;
                const f32 size = pixel * chair.Size;
                ui.Shape(at - glm::vec2(size, 0.0f), { 2.0f * size, 6.0f * size }, dark, 0.0f);
                ui.Shape(at + glm::vec2(-4.0f, 5.0f) * size, glm::vec2(8.0f, 4.5f) * size, dark, 0.0f);
            }
        }
        ui.Picture(m_Shade, { 0.0f, 0.0f }, screen);
        const f32 unit = screen.y / 1080.0f;
        for (u32 i = 0; i < kFlakes; ++i)
        {
            const Flake flake = FlakeAt(i, screen.x / unit, seconds);
            // Two circles give a soft edge.
            for (const f32 part : { 1.5f, 1.0f })
            {
                const f32 radius = flake.Radius * part * unit;
                ui.Shape(flake.At * unit - glm::vec2(radius), glm::vec2(2.0f * radius), { 1.0f, 0.953f, 0.863f, flake.Alpha * (part > 1.0f ? 0.35f : 0.75f) },
                         radius);
            }
        }
    }
} // namespace Kestrel::Menu
