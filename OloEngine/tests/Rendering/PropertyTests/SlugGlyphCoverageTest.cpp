// OLO_TEST_LAYER: L8
// =============================================================================
// SlugGlyphCoverageTest.cpp
//
// Every glyph of the shipped fonts draws without stray coverage (#2109).
//
// Roboto-Bold's "h" drew with a slice missing: one of its band curve lists
// crossed the end of a band texture row, and the shader read the rest of the
// list from past the last column. Which glyph that hits depends on the font and
// the codepoints loaded, so nothing short of drawing all of them finds it.
//
// Which glyphs must draw is decided by the font file, never by what the engine
// packed: a glyph it drops leaves its place on the page empty and fails.
//
// Glyphs are drawn white on black through the scene's UI overlay, the path the
// games' menus use, and compared with stb_truetype's rasterisation of the same
// outline at the same subpixel position:
//   - a pixel whose whole 3x3 neighbourhood the reference fills must be filled;
//   - a pixel whose whole 3x3 neighbourhood it leaves empty must be empty;
//   - no pixel may differ from the reference by kEdgeTolerance or more. The two
//     rasterisers antialias corners differently, so an outline pixel of a sharp
//     or self-overlapping shape legitimately differs a lot.
//
// Runs in the default process (OpenGL) and in --olo-rhi=vulkan.
//
// Classification: L8 (full pipeline + RGBA8 readback of the composited frame).
// =============================================================================

#include "OloEnginePCH.h"

#include "RenderPropertyTest.h"
#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "TestTrueType.h"

#include "OloEngine/Core/UTF8.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/UI/UIRenderer.h"
#include "OloEngine/UI/UITextLayout.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>
#include <stb_image/stb_truetype.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr i32 kWidth = 1920;
        constexpr i32 kHeight = 1080;

        // Where a glyph's origin sits inside its pixel. Off centre on both axes, so
        // no stem edge lands on a pixel boundary by luck.
        constexpr glm::vec2 kSubpixel{ 0.7f, 0.2f };

        // Drawn coverage a filled pixel must reach, and an empty one must not.
        constexpr i32 kFilled = 243;
        constexpr i32 kEmpty = 13;
        // The cases below reach 149 at most, on sharp and self-overlapping shapes.
        // A curve missing from a list reaches 255.
        constexpr i32 kEdgeTolerance = 180;

        struct ShippedFont
        {
            std::string Name;
            std::vector<u8> Bytes;
            stbtt_fontinfo Info{};
            f32 PixelsPerUnitAtOnePixel = 0.0f;
            Ref<Font> Drawn;
            std::vector<u32> Codepoints; // loaded, and with an outline in the file; ascending
        };

        struct PlacedGlyph
        {
            const ShippedFont* Source = nullptr;
            u32 Codepoint = 0;
            f32 Size = 0.0f;
            glm::ivec2 Box{ 0 };    // top left of the reference bitmap, in the frame
            glm::ivec2 Extent{ 0 }; // its size
            glm::vec2 Origin{ 0.0f };
        };

        using Page = std::vector<PlacedGlyph>;

        [[nodiscard]] fs::path FontRoot()
        {
            for (const char* candidate : { "assets/fonts", "OloEditor/assets/fonts" })
            {
                if (std::error_code ec; fs::is_directory(candidate, ec))
                    return candidate;
            }
            return {};
        }

        enum class GlyphSet : u8
        {
            EngineDefault, // the codepoints the engine loads when asked for none
            All,           // every glyph in the file, with or without a codepoint of its own
        };

        // Every font under assets/fonts.
        [[nodiscard]] std::vector<std::unique_ptr<ShippedFont>> LoadShippedFonts(GlyphSet which)
        {
            std::vector<fs::path> files;
            for (const auto& entry : fs::recursive_directory_iterator(FontRoot()))
            {
                if (entry.path().extension() == ".ttf")
                    files.push_back(entry.path());
            }
            std::ranges::sort(files);

            std::vector<std::unique_ptr<ShippedFont>> fonts;
            for (const auto& file : files)
            {
                auto font = std::make_unique<ShippedFont>();
                font->Name = file.stem().string();
                std::ifstream stream(file, std::ios::binary);
                font->Bytes.assign(std::istreambuf_iterator<char>(stream), {});
                if (which == GlyphSet::All)
                    font->Bytes = TrueType::MapEveryGlyph(std::move(font->Bytes));
                if (font->Bytes.empty() || !stbtt_InitFont(&font->Info, font->Bytes.data(), 0))
                {
                    ADD_FAILURE() << "could not parse " << file.string();
                    continue;
                }
                int ascent = 0;
                int descent = 0;
                int lineGap = 0;
                stbtt_GetFontVMetrics(&font->Info, &ascent, &descent, &lineGap);
                font->PixelsPerUnitAtOnePixel = 1.0f / static_cast<f32>(ascent - descent);

                const FontCodepointRange everyGlyph{ TrueType::kFirstCodepoint, TrueType::kFirstCodepoint + static_cast<u32>(font->Info.numGlyphs) - 1 };
                font->Drawn = which == GlyphSet::All ? Font::Create(font->Name, font->Bytes, { &everyGlyph, 1 }) : Font::Create(file);
                if (!font->Drawn || !font->Drawn->IsLoaded())
                {
                    ADD_FAILURE() << "could not load " << file.string();
                    continue;
                }
                for (const FontCodepointRange& range : font->Drawn->GetRanges())
                {
                    for (u32 codepoint = range.First; codepoint <= range.Last; ++codepoint)
                    {
                        if (TrueType::HasOutline(font->Info, stbtt_FindGlyphIndex(&font->Info, static_cast<int>(codepoint))))
                            font->Codepoints.push_back(codepoint);
                    }
                }
                fonts.push_back(std::move(font));
            }
            return fonts;
        }

        // Fills frames left to right, top to bottom.
        class PageLayout
        {
          public:
            void Add(const ShippedFont& font, u32 codepoint, f32 size)
            {
                const f32 scale = font.PixelsPerUnitAtOnePixel * size;
                int x0 = 0;
                int y0 = 0;
                int x1 = 0;
                int y1 = 0;
                stbtt_GetGlyphBitmapBoxSubpixel(&font.Info, stbtt_FindGlyphIndex(&font.Info, static_cast<int>(codepoint)),
                                                scale, scale, kSubpixel.x, kSubpixel.y, &x0, &y0, &x1, &y1);
                const glm::ivec2 extent{ x1 - x0, y1 - y0 };
                if (extent.x <= 0 || extent.y <= 0)
                    return;

                if (m_Cursor.x + extent.x + kGap > kWidth)
                {
                    m_Cursor = { kGap, m_Cursor.y + m_RowHeight + kGap };
                    m_RowHeight = 0;
                }
                if (m_Pages.empty() || m_Cursor.y + extent.y + kGap > kHeight)
                {
                    m_Pages.emplace_back();
                    m_Cursor = { kGap, kGap };
                    m_RowHeight = 0;
                }
                m_Pages.back().push_back({ &font, codepoint, size, m_Cursor, extent,
                                           glm::vec2(m_Cursor - glm::ivec2(x0, y0)) + kSubpixel });
                m_Cursor.x += extent.x + kGap;
                m_RowHeight = std::max(m_RowHeight, extent.y);
            }

            [[nodiscard]] const std::vector<Page>& Pages() const
            {
                return m_Pages;
            }

            // Clear pixels between two glyphs, and around the frame.
            static constexpr i32 kGap = 6;

          private:
            std::vector<Page> m_Pages;
            glm::ivec2 m_Cursor{ kGap };
            i32 m_RowHeight = 0;
        };

        // Scene::SetUIOverlay takes a plain function.
        const Page* s_Page = nullptr;

        void DrawPage(u32 width, u32 height)
        {
            if (!s_Page)
                return;
            UIRenderer::DrawRect({ 0.0f, 0.0f }, { static_cast<f32>(width), static_cast<f32>(height) }, { 0.0f, 0.0f, 0.0f, 1.0f });
            Renderer2D::TextParams params;
            params.Color = glm::vec4(1.0f);
            for (const PlacedGlyph& glyph : *s_Page)
            {
                std::string text;
                UTF8::EncodeCodepoint(glyph.Codepoint, text);
                Renderer2D::DrawString(text, glyph.Source->Drawn, UITextLayout::GlyphTransform(glyph.Origin, glyph.Size), params);
            }
        }

        struct Tally
        {
            u32 Glyphs = 0;
            u32 BadGlyphs = 0;
            u64 InsidePixels = 0;
            u64 OutsidePixels = 0;
            i32 WorstDifference = 0;
            std::ostringstream Report;
        };

        // `frame` is the drawn coverage, top row first.
        void Compare(const PlacedGlyph& glyph, const std::vector<u8>& frame, Tally& tally)
        {
            // The reference with a border two pixels wide: one to look for stray
            // coverage in, one so its neighbours exist.
            constexpr i32 kBorder = 2;
            const glm::ivec2 size = glyph.Extent + 2 * kBorder;
            std::vector<u8> reference(static_cast<sizet>(size.x) * static_cast<sizet>(size.y), 0);
            const f32 scale = glyph.Source->PixelsPerUnitAtOnePixel * glyph.Size;
            stbtt_MakeGlyphBitmapSubpixel(&glyph.Source->Info, reference.data() + static_cast<sizet>(kBorder * size.x + kBorder),
                                          glyph.Extent.x, glyph.Extent.y, size.x, scale, scale, kSubpixel.x, kSubpixel.y,
                                          stbtt_FindGlyphIndex(&glyph.Source->Info, static_cast<int>(glyph.Codepoint)));

            u32 holes = 0;
            u32 specks = 0;
            u32 wrongEdges = 0;
            for (i32 y = 1; y < size.y - 1; ++y)
            {
                for (i32 x = 1; x < size.x - 1; ++x)
                {
                    u8 lowest = 255;
                    u8 highest = 0;
                    for (i32 ny = y - 1; ny <= y + 1; ++ny)
                    {
                        for (i32 nx = x - 1; nx <= x + 1; ++nx)
                        {
                            const u8 value = reference[static_cast<sizet>(ny * size.x + nx)];
                            lowest = std::min(lowest, value);
                            highest = std::max(highest, value);
                        }
                    }
                    const glm::ivec2 at = glyph.Box + glm::ivec2(x, y) - kBorder;
                    const i32 drawn = frame[static_cast<sizet>(at.y * kWidth + at.x)];
                    const i32 difference = std::abs(drawn - static_cast<i32>(reference[static_cast<sizet>(y * size.x + x)]));
                    tally.WorstDifference = std::max(tally.WorstDifference, difference);
                    if (lowest >= 254)
                    {
                        ++tally.InsidePixels;
                        holes += drawn < kFilled ? 1u : 0u;
                    }
                    else if (highest <= 1)
                    {
                        ++tally.OutsidePixels;
                        specks += drawn > kEmpty ? 1u : 0u;
                    }
                    wrongEdges += difference >= kEdgeTolerance ? 1u : 0u;
                }
            }

            ++tally.Glyphs;
            if (holes + specks + wrongEdges > 0)
            {
                ++tally.BadGlyphs;
                if (tally.BadGlyphs <= 60)
                {
                    tally.Report << "  " << glyph.Source->Name << " U+" << std::hex << glyph.Codepoint << std::dec << " at "
                                 << glyph.Size << " px: " << holes << " unfilled inside, " << specks << " filled outside, "
                                 << wrongEdges << " off by " << kEdgeTolerance << "+\n";
                }
            }
        }
    } // namespace

    class SlugGlyphCoverageTest : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            GetScene().SetRenderingPath(GetParam());
            GetScene().CreateEntity("Camera").AddComponent<CameraComponent>().Primary = true;
            EnableRendering(kWidth, kHeight);
            GetScene().SetUIOverlay(&DrawPage);
        }

        void TearDown() override
        {
            s_Page = nullptr;
            RendererAttachedTest::TearDown();
        }

        // Draw `page` and leave its red channel in `coverage`, top row first.
        void DrawAndRead(const Page& page, std::vector<u8>& coverage)
        {
            s_Page = &page;
            RunFrames(1);
            std::vector<u8> rgba;
            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(rgba, width, height));
            ASSERT_EQ(width, static_cast<u32>(kWidth));
            ASSERT_EQ(height, static_cast<u32>(kHeight));
            ASSERT_EQ(rgba.size(), static_cast<sizet>(kWidth) * kHeight * 4u);
            coverage.resize(static_cast<sizet>(kWidth) * kHeight);
            for (i32 y = 0; y < kHeight; ++y)
            {
                const u8* source = rgba.data() + static_cast<sizet>(kHeight - 1 - y) * kWidth * 4u;
                u8* row = coverage.data() + static_cast<sizet>(y) * kWidth;
                for (i32 x = 0; x < kWidth; ++x)
                    row[x] = source[x * 4];
            }
        }

        // Draw every page and hold each glyph to the reference. `evidence` names
        // the PNG of the first page (empty: none).
        void ExpectGlyphsMatchReference(const PageLayout& layout, const std::string& evidence, Tally& tally)
        {
            ASSERT_FALSE(layout.Pages().empty());
            std::vector<u8> coverage;
            for (const Page& page : layout.Pages())
            {
                DrawAndRead(page, coverage);
                if (HasFatalFailure())
                    return;
                for (const PlacedGlyph& glyph : page)
                    Compare(glyph, coverage, tally);
                if (!evidence.empty() && &page == &layout.Pages().front())
                {
                    const fs::path file = fs::path("assets/tests/visual") / (evidence + ".png");
                    fs::create_directories(file.parent_path());
                    EXPECT_NE(stbi_write_png(file.string().c_str(), kWidth, kHeight, 1, coverage.data(), kWidth), 0);
                }
            }
            std::cout << "[SlugGlyphCoverage] " << TestRenderBackend::EvidenceBackendPrefix() << " " << tally.Glyphs << " glyphs on "
                      << layout.Pages().size() << " pages, " << tally.InsidePixels << " inside and " << tally.OutsidePixels
                      << " outside pixels, worst difference " << tally.WorstDifference << "/255, " << tally.BadGlyphs << " wrong\n";
            EXPECT_EQ(tally.BadGlyphs, 0u) << tally.BadGlyphs << " of " << tally.Glyphs << " glyphs do not match their outline:\n"
                                           << tally.Report.str();
            // The reference found an interior to check, so an empty frame cannot pass.
            EXPECT_GT(tally.InsidePixels, 10'000u);
        }
    };

    // Roboto-Bold's "h" at the sizes the UI uses, then letters that broke in the
    // other fonts, on each render path.
    TEST_P(SlugGlyphCoverageTest, ReportedGlyphsAreCleanOnEveryPath)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto fonts = LoadShippedFonts(GlyphSet::EngineDefault);
        const auto robotoBold = std::ranges::find(fonts, std::string("Roboto-Bold"), &ShippedFont::Name);
        ASSERT_NE(robotoBold, fonts.end());

        PageLayout layout;
        for (const f32 size : { 11.0f, 13.0f, 15.0f, 16.0f, 18.0f, 20.0f, 24.0f, 32.0f, 48.0f, 64.0f, 96.0f, 128.0f })
            layout.Add(**robotoBold, U'h', size);
        for (const f32 size : { 15.0f, 24.0f, 48.0f })
        {
            for (const auto& font : fonts)
            {
                for (const char32_t letter : std::u32string_view(U"hgejSR\u00CA\u00C5\u00F3\u00F5"))
                {
                    if (std::ranges::binary_search(font->Codepoints, static_cast<u32>(letter)))
                        layout.Add(*font, static_cast<u32>(letter), size);
                }
            }
        }
        ASSERT_EQ(layout.Pages().size(), 1u);

        const char* const path = GetParam() == RenderingPath::Forward ? "Forward" : GetParam() == RenderingPath::ForwardPlus ? "ForwardPlus"
                                                                                                                             : "Deferred";
        Tally tally;
        ExpectGlyphsMatchReference(layout, TestRenderBackend::EvidenceName("SlugGlyphs") + path, tally);
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, SlugGlyphCoverageTest,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const auto& info)
                             {
                                 return std::string(info.param == RenderingPath::Forward ? "Forward" : info.param == RenderingPath::ForwardPlus ? "ForwardPlus"
                                                                                                                                                : "Deferred");
                             });

    // Text is laid over the finished frame, so one render path carries the sweep
    // over every glyph.
    class SlugGlyphSweepTest : public SlugGlyphCoverageTest
    {
    };

    INSTANTIATE_TEST_SUITE_P(Overlay, SlugGlyphSweepTest, ::testing::Values(RenderingPath::Forward));

    TEST_P(SlugGlyphSweepTest, EveryGlyphTheEngineLoadsMatchesItsOutline)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto fonts = LoadShippedFonts(GlyphSet::EngineDefault);
        PageLayout layout;
        for (const f32 size : { 11.0f, 15.0f, 24.0f, 48.0f, 96.0f })
        {
            for (const auto& font : fonts)
            {
                for (const u32 codepoint : font->Codepoints)
                    layout.Add(*font, codepoint, size);
            }
        }
        Tally tally;
        ExpectGlyphsMatchReference(layout, {}, tally);
        EXPECT_GT(tally.Glyphs, 5u * 3000u);
    }

    // Also the glyphs only a shaper would pick. A font loaded with other glyphs packs
    // its textures differently, so others land on a row's end too.
    TEST_P(SlugGlyphSweepTest, EveryGlyphInTheFontFilesMatchesItsOutline)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto fonts = LoadShippedFonts(GlyphSet::All);
        PageLayout layout;
        for (const f32 size : { 15.0f, 48.0f })
        {
            for (const auto& font : fonts)
            {
                for (const u32 codepoint : font->Codepoints)
                    layout.Add(*font, codepoint, size);
            }
        }
        Tally tally;
        ExpectGlyphsMatchReference(layout, {}, tally);
        EXPECT_GT(tally.Glyphs, 2u * 14'000u);
    }
} // namespace OloEngine::Tests
