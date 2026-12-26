// OLO_TEST_LAYER: unit

// Large pictures without a GPU (#2183): how a picture is cut into tiles, that the tiles put
// together are the picture, and the PNG that is written.

#include "OloEnginePCH.h"

#include "../TestTempDir.h"

#include "OloEngine/Renderer/PngWriter.h"
#include "OloEngine/Renderer/RendererMemoryBudget.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Scene/ScenePictureCapture.h"

#include <gtest/gtest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image/stb_image.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // A picture in which every pixel and channel is told apart from its neighbours.
        std::vector<u8> Pattern(const u32 width, const u32 height)
        {
            std::vector<u8> rgb(static_cast<sizet>(width) * height * 3);
            for (u32 y = 0; y < height; ++y)
            {
                for (u32 x = 0; x < width; ++x)
                {
                    u8* pixel = rgb.data() + (static_cast<sizet>(y) * width + x) * 3;
                    pixel[0] = static_cast<u8>(x * 7 + y * 3);
                    pixel[1] = static_cast<u8>(x ^ (y * 5));
                    pixel[2] = static_cast<u8>((x / 9 + y / 4) * 31);
                }
            }
            return rgb;
        }

        // What a view of one tile would have drawn: the picture's pixels, and black beyond it.
        std::vector<u8> ViewOf(const std::vector<u8>& picture, const PictureTiles& tiles, const u32 column, const u32 row, const bool bottomUp)
        {
            const u32 width = tiles.ViewWidth();
            const u32 height = tiles.ViewHeight();
            std::vector<u8> rgba(static_cast<sizet>(width) * height * 4);
            for (u32 y = 0; y < height; ++y)
            {
                for (u32 x = 0; x < width; ++x)
                {
                    const i64 px = static_cast<i64>(column) * tiles.CellWidth + x - tiles.Margin;
                    const i64 py = static_cast<i64>(row) * tiles.CellHeight + y - tiles.Margin;
                    if (px < 0 || py < 0 || px >= tiles.Width || py >= tiles.Height)
                        continue;
                    const u32 line = bottomUp ? height - 1 - y : y;
                    std::copy_n(picture.data() + (static_cast<sizet>(py) * tiles.Width + static_cast<sizet>(px)) * 3, 3,
                                rgba.data() + (static_cast<sizet>(line) * width + x) * 4);
                }
            }
            return rgba;
        }

        std::vector<u8> Taken(PictureStitcher& stitcher)
        {
            const auto picture = stitcher.Take();
            return { picture.GetData(), picture.GetData() + picture.Num() };
        }

        std::string FileText(const std::filesystem::path& file)
        {
            std::ifstream in(file, std::ios::binary);
            return { std::istreambuf_iterator<char>(in), {} };
        }
    } // namespace

    TEST(PictureTiles, TilesPutTogetherAreThePictureInBothRowOrders)
    {
        struct Cut
        {
            u32 Width, Height, PerSide, Margin;
        };
        // One tile, an even cut, one that does not divide, and a margin as wide as a cell.
        for (const Cut cut : { Cut{ 64, 40, 1, 16 }, Cut{ 96, 64, 2, 16 }, Cut{ 131, 77, 3, 10 }, Cut{ 60, 60, 4, 96 } })
        {
            const auto picture = Pattern(cut.Width, cut.Height);
            const auto tiles = PictureTiles::Cut(cut.Width, cut.Height, cut.PerSide, cut.Margin);
            for (const bool bottomUp : { false, true })
            {
                PictureStitcher stitcher(tiles);
                for (u32 i = 0; i < tiles.Count(); ++i)
                {
                    EXPECT_FALSE(stitcher.IsComplete());
                    ASSERT_TRUE(stitcher.Add(ViewOf(picture, tiles, i % tiles.Columns, i / tiles.Columns, bottomUp), bottomUp));
                }
                ASSERT_TRUE(stitcher.IsComplete());
                EXPECT_EQ(Taken(stitcher), picture) << cut.Width << " x " << cut.Height << " in " << cut.PerSide << ", bottom up " << bottomUp;
            }
        }
    }

    TEST(PictureTiles, NeighboursThatDifferFadeIntoEachOther)
    {
        // Two columns, one all 100 and one all 110: the change is spread over the fade, not a line.
        const auto tiles = PictureTiles::Cut(200, 200, 2, 40);
        PictureStitcher stitcher(tiles);
        for (u32 i = 0; i < tiles.Count(); ++i)
        {
            const std::vector<u8> flat(static_cast<sizet>(tiles.ViewWidth()) * tiles.ViewHeight() * 4, i % 2 == 0 ? u8{ 100 } : u8{ 110 });
            ASSERT_TRUE(stitcher.Add(flat, false));
        }
        const auto picture = Taken(stitcher);
        for (u32 x = 1; x < 200; ++x)
        {
            const int step = static_cast<int>(picture[(100 * 200 + x) * 3]) - static_cast<int>(picture[(100 * 200 + x - 1) * 3]);
            EXPECT_GE(step, 0);
            EXPECT_LE(step, 1) << "at x " << x;
        }
        EXPECT_EQ(picture[(100 * 200 + 79) * 3], 100);
        EXPECT_EQ(picture[(100 * 200 + 120) * 3], 110);
    }

    TEST(PictureTiles, RefusesATileOfAnotherSizeAndOneTooMany)
    {
        const auto tiles = PictureTiles::Cut(32, 32, 1, 8);
        PictureStitcher stitcher(tiles);
        EXPECT_FALSE(stitcher.Add(std::vector<u8>(16), false));
        const std::vector<u8> view(32u * 32u * 4u);
        EXPECT_TRUE(stitcher.Add(view, false));
        EXPECT_FALSE(stitcher.Add(view, false));
    }

    TEST(PictureTiles, ATilesProjectionShowsItsPartOfThePicture)
    {
        const auto tiles = PictureTiles::Cut(1920, 1080, 3, 96);
        const glm::mat4 whole = glm::perspective(0.8f, 1920.0f / 1080.0f, 0.5f, 5000.0f);
        for (u32 row = 0; row < tiles.Rows; ++row)
        {
            for (u32 column = 0; column < tiles.Columns; ++column)
            {
                const glm::mat4 part = tiles.Projection(column, row, whole);
                for (const glm::vec4 point : { glm::vec4(3, 2, -20, 1), glm::vec4(-40, 11, -90, 1), glm::vec4(0.1f, -0.2f, -1, 1) })
                {
                    const auto pixel = [&point](const glm::mat4& projection, const f32 width, const f32 height)
                    {
                        const glm::vec4 clip = projection * point;
                        return glm::vec3((clip.x / clip.w * 0.5f + 0.5f) * width, (0.5f - clip.y / clip.w * 0.5f) * height, clip.z / clip.w);
                    };
                    const glm::vec3 inPicture = pixel(whole, 1920.0f, 1080.0f);
                    const glm::vec3 inTile = pixel(part, static_cast<f32>(tiles.ViewWidth()), static_cast<f32>(tiles.ViewHeight()));
                    EXPECT_NEAR(inTile.x - static_cast<f32>(tiles.Margin) + static_cast<f32>(column * tiles.CellWidth), inPicture.x, 0.05f);
                    EXPECT_NEAR(inTile.y - static_cast<f32>(tiles.Margin) + static_cast<f32>(row * tiles.CellHeight), inPicture.y, 0.05f);
                    EXPECT_NEAR(inTile.z, inPicture.z, 1.0e-5f) << "the depth is the whole picture's";
                }
            }
        }
    }

    TEST(PictureTiles, AmbientOcclusionFindsATilesViewPositions)
    {
        // GTAO and the sphere proxies rebuild a pixel's view position from its depth. With the
        // projection's offset left out, a tile's positions were those of a view straight ahead.
        const auto tiles = PictureTiles::Cut(1920, 1080, 3, 96);
        const glm::mat4 whole = glm::perspective(0.8f, 1920.0f / 1080.0f, 0.5f, 5000.0f);
        glm::mat4 flipped(1.0f);
        flipped[1][1] = -1.0f; // the row order of the Vulkan seam
        for (const glm::mat4& rows : { glm::mat4(1.0f), flipped })
        {
            for (const glm::mat4& projection : { rows * whole, rows * tiles.Projection(0, 0, whole), rows * tiles.Projection(2, 1, whole) })
            {
                const auto toView = RHI::ScreenToViewOf(projection);
                const glm::vec4 point{ -7.0f, 4.0f, -30.0f, 1.0f };
                const glm::vec4 clip = projection * point;
                const glm::vec2 uv = glm::vec2(clip) / clip.w * 0.5f + 0.5f;
                EXPECT_LT(glm::distance((toView.Mul * uv + toView.Add) * 30.0f, glm::vec2(point)), 1.0e-3f);
            }
        }
    }

    TEST(ScenePictureCapture, SaysThatItsViewIsReducedHoweverLongAgoMemoryRanShort)
    {
        // The governor's decision for two views: the screen's asks for nothing it cannot have, the
        // picture's for the blur the player chose.
        static constexpr RenderViewId kPicture{ 3 };
        MemoryQualityConfig wanted;
        wanted.Techniques = MemoryTechniqueBit(MemoryTechnique::DepthOfField);
        const auto decide = [&wanted](const u32 level)
        {
            MemoryAdmissionSnapshot admission;
            admission.Level = level;
            admission.Views.Add({ kMainRenderView.Value, MemoryQualityConfig{}, ReduceMemoryQuality(MemoryQualityConfig{}, level) });
            admission.Views.Add({ kPicture.Value, wanted, ReduceMemoryQuality(wanted, level) });
            return admission;
        };
        EXPECT_FALSE(ScenePictureCapture::IsViewReduced(decide(0), kPicture));
        EXPECT_FALSE(ScenePictureCapture::IsViewReduced(decide(1), kPicture)) << "idle memory given back is not in the picture";
        const auto shortOfMemory = decide(15);
        ASSERT_FALSE(shortOfMemory.Views[1].Realized.Has(MemoryTechnique::DepthOfField));
        EXPECT_TRUE(ScenePictureCapture::IsViewReduced(shortOfMemory, kPicture));
        EXPECT_FALSE(ScenePictureCapture::IsViewReduced(shortOfMemory, RenderViewId{ 4 })) << "a view it decided nothing for";
    }

    TEST(PngWriter, WritesWhatAReaderReadsBackAndNothingElse)
    {
        constexpr u32 kWidth = 700;
        constexpr u32 kHeight = 611;
        const auto rgb = Pattern(kWidth, kHeight);
        const auto file = TempDir() / "new folder" / "picture.png";
        std::string reason;
        ASSERT_TRUE(WritePng(file, kWidth, kHeight, rgb, reason)) << reason;

        const std::string bytes = FileText(file);
        int width = 0;
        int height = 0;
        int channels = 0;
        stbi_uc* read = ::stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &width, &height, &channels, 0);
        ASSERT_NE(read, nullptr) << stbi_failure_reason();
        EXPECT_EQ(width, static_cast<int>(kWidth));
        EXPECT_EQ(height, static_cast<int>(kHeight));
        EXPECT_EQ(channels, 3);
        EXPECT_TRUE(std::equal(rgb.begin(), rgb.end(), read));
        ::stbi_image_free(read);

        // The chunks, by their lengths: the picture and no text, time or program name (a picture
        // is shared, and nothing in it may say who made it).
        std::vector<std::string> chunks;
        for (sizet at = 8; at + 8 <= bytes.size();)
        {
            u32 length = 0;
            for (u32 i = 0; i < 4; ++i)
                length = length << 8u | static_cast<u8>(bytes[at + i]);
            const std::string type = bytes.substr(at + 4, 4);
            if (chunks.empty() || chunks.back() != type)
                chunks.push_back(type);
            at += 12 + static_cast<sizet>(length);
        }
        EXPECT_EQ(chunks, (std::vector<std::string>{ "IHDR", "sRGB", "IDAT", "IEND" }));
    }

    TEST(PngWriter, RefusesPixelsThatDoNotFitTheSize)
    {
        const auto file = TempFile("refused.png");
        std::string reason;
        EXPECT_FALSE(WritePng(file, 10, 10, std::vector<u8>(299), reason));
        EXPECT_FALSE(reason.empty());
        EXPECT_FALSE(WritePng(file, 0, 10, {}, reason));
        EXPECT_FALSE(std::filesystem::exists(file));
    }
} // namespace OloEngine::Tests
