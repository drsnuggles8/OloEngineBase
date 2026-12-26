#include "OloEnginePCH.h"
#include "OloEngine/Scene/ScenePictureCapture.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Renderer/AutoExposure.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RendererMemoryBudget.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <utility>

namespace OloEngine
{
    namespace
    {
        // Both APIs guarantee at least this much of a texture's side on the hardware we support.
        constexpr u32 kMaxPictureViewSide = 16384;
        constexpr u32 kMaxPictureSide = 32768;
        constexpr u32 kMaxPictureTilesPerSide = 8;
        // Wider than what the screen-space effects read round a pixel.
        constexpr u32 kPictureMargin = 96;
        // This many frames in a row asked for and not drawn: the scene does not render any more
        // (a minimised window, a lost device). About a second.
        constexpr u32 kPictureMissedFrames = 60;

        [[nodiscard]] std::span<const u8> BytesOf(const TArray<u8>& bytes)
        {
            return { bytes.GetData(), static_cast<sizet>(bytes.Num()) };
        }

        [[nodiscard]] u8 FadeByte(const u8 from, const u8 to, const u32 weight) // weight 0 to 256
        {
            return static_cast<u8>((from * (256u - weight) + to * weight + 128u) >> 8u);
        }

        // How much of the new tile shows `at` pixels into a fade `length` pixels long.
        [[nodiscard]] u32 FadeWeight(const u32 at, const u32 length)
        {
            return at >= length ? 256u : (512u * at + 256u) / (2u * length);
        }
    } // namespace

    // ── Tiles ───────────────────────────────────────────────────────────────

    PictureTiles PictureTiles::Cut(const u32 width, const u32 height, const u32 perSide, const u32 margin)
    {
        const u32 side = std::max(perSide, 1u);
        PictureTiles tiles;
        tiles.Width = width;
        tiles.Height = height;
        tiles.Columns = side;
        tiles.Rows = side;
        tiles.CellWidth = (width + side - 1) / side;
        tiles.CellHeight = (height + side - 1) / side;
        // A fade takes half a margin from both neighbours, so two of them fit in a cell.
        tiles.Margin = side == 1 ? 0 : std::min({ margin, tiles.CellWidth, tiles.CellHeight });
        return tiles;
    }

    glm::mat4 PictureTiles::Projection(const u32 column, const u32 row, const glm::mat4& whole) const
    {
        const f32 width = static_cast<f32>(Width);
        const f32 height = static_cast<f32>(Height);
        const f32 viewWidth = static_cast<f32>(ViewWidth());
        const f32 viewHeight = static_cast<f32>(ViewHeight());
        // The view's middle in the whole picture's clip space: x to the right, y up.
        const f32 left = static_cast<f32>(column * CellWidth) - static_cast<f32>(Margin);
        const f32 top = static_cast<f32>(row * CellHeight) - static_cast<f32>(Margin);
        const f32 x = 2.0f * (left + 0.5f * viewWidth) / width - 1.0f;
        const f32 y = 1.0f - 2.0f * (top + 0.5f * viewHeight) / height;
        return glm::scale(glm::mat4(1.0f), glm::vec3(width / viewWidth, height / viewHeight, 1.0f)) *
               glm::translate(glm::mat4(1.0f), glm::vec3(-x, -y, 0.0f)) * whole;
    }

    PictureStitcher::PictureStitcher(const PictureTiles& tiles)
        : m_Tiles(tiles), m_Fade(tiles.Margin / 2)
    {
        m_Strip.SetNumZeroed(static_cast<i32>(static_cast<sizet>(tiles.Width) * (tiles.CellHeight + 2 * m_Fade) * 3));
        m_Picture.SetNumZeroed(static_cast<i32>(static_cast<sizet>(tiles.Width) * tiles.Height * 3));
    }

    bool PictureStitcher::Add(const std::span<const u8> rgba, const bool bottomUp)
    {
        const u32 viewWidth = m_Tiles.ViewWidth();
        const u32 viewHeight = m_Tiles.ViewHeight();
        if (IsComplete() || rgba.size() != static_cast<sizet>(viewWidth) * viewHeight * 4)
            return false;
        const u32 column = m_Next % m_Tiles.Columns;
        const u32 row = m_Next / m_Tiles.Columns;

        // This tile's part of the strip: its cell and a fade on each side, inside the picture.
        const u32 cell = column * m_Tiles.CellWidth;
        const u32 from = column > 0 ? cell - m_Fade : 0;
        const u32 to = column + 1 < m_Tiles.Columns ? cell + m_Tiles.CellWidth + m_Fade : m_Tiles.Width;
        const u32 stripHeight = m_Tiles.CellHeight + 2 * m_Fade;
        for (u32 y = 0; y < stripHeight; ++y)
        {
            const u32 line = y + m_Tiles.Margin - m_Fade;
            const u8* in = rgba.data() + static_cast<sizet>(bottomUp ? viewHeight - 1 - line : line) * viewWidth * 4;
            u8* out = m_Strip.GetData() + static_cast<sizet>(y) * m_Tiles.Width * 3;
            for (u32 x = from; x < std::min(to, m_Tiles.Width); ++x)
            {
                const u8* pixel = in + static_cast<sizet>(x + m_Tiles.Margin - cell) * 4;
                const u32 weight = column > 0 ? FadeWeight(x - from, 2 * m_Fade) : 256u;
                for (u32 c = 0; c < 3; ++c)
                    out[static_cast<sizet>(x) * 3 + c] = weight == 256u ? pixel[c] : FadeByte(out[static_cast<sizet>(x) * 3 + c], pixel[c], weight);
            }
        }
        ++m_Next;
        if (column + 1 == m_Tiles.Columns)
            AddRowToPicture(row);
        return true;
    }

    void PictureStitcher::AddRowToPicture(const u32 row)
    {
        const u32 cell = row * m_Tiles.CellHeight;
        const u32 from = row > 0 ? cell - m_Fade : 0;
        const u32 to = std::min(row + 1 < m_Tiles.Rows ? cell + m_Tiles.CellHeight + m_Fade : m_Tiles.Height, m_Tiles.Height);
        const sizet bytes = static_cast<sizet>(m_Tiles.Width) * 3;
        for (u32 y = from; y < to; ++y)
        {
            const u8* in = m_Strip.GetData() + static_cast<sizet>(y + m_Fade - cell) * bytes;
            u8* out = m_Picture.GetData() + static_cast<sizet>(y) * bytes;
            const u32 weight = row > 0 ? FadeWeight(y - from, 2 * m_Fade) : 256u;
            if (weight == 256u)
                std::memcpy(out, in, bytes);
            else
                for (sizet i = 0; i < bytes; ++i)
                    out[i] = FadeByte(out[i], in[i], weight);
        }
    }

    TArray<u8> PictureStitcher::Take()
    {
        OLO_CORE_ASSERT(IsComplete(), "PictureStitcher::Take before the last tile");
        return std::exchange(m_Picture, TArray<u8>());
    }

    // ── The capture ─────────────────────────────────────────────────────────

    ScenePictureCapture::~ScenePictureCapture()
    {
        End();
    }

    u64 ScenePictureCapture::EstimateViewBytes(const u32 width, const u32 height)
    {
        // The shadow maps, which do not depend on the view's size, and the frame graph's targets
        // and histories, which do (docs/analysis/multi-view-cost-1352.md).
        constexpr u64 kFixed = 512ull << 20u;
        constexpr u64 kPerPixel = 256;
        return kFixed + kPerPixel * width * height;
    }

    bool ScenePictureCapture::IsViewReduced(const MemoryAdmissionSnapshot& admission, const RenderViewId view)
    {
        for (const auto& decision : admission.Views)
        {
            if (decision.View != view.Value)
                continue;
            MemoryQualityConfig shown = decision.Realized;
            shown.TransientPoolSpare = decision.Requested.TransientPoolSpare;
            return !(shown == decision.Requested);
        }
        return false;
    }

    bool ScenePictureCapture::Begin(Scene& scene, const Request& request, std::string& outReason)
    {
        const auto refuse = [&outReason](std::string reason)
        {
            outReason = std::move(reason);
            return false;
        };
        if (m_Scene)
            return refuse("a picture is already being taken");
        const auto* look = scene.GetPresentationOverride();
        if (!look || !look->OwnView)
            return refuse("the scene has no presentation override with a view to draw the picture from");
        if (!Renderer3D::IsInitialized() || !scene.IsRenderingEnabled())
            return refuse("nothing is drawn");
        // The picture's bytes are held in one array, which counts them in 32 bits.
        if (request.Width == 0 || request.Height == 0 || request.Width > kMaxPictureSide || request.Height > kMaxPictureSide ||
            static_cast<u64>(request.Width) * request.Height * 3 > static_cast<u64>(std::numeric_limits<i32>::max()))
            return refuse(std::format("a picture of {} x {} is too large", request.Width, request.Height));

        PictureTiles tiles;
        for (u32 side = std::max(request.TilesPerSide, 1u); side <= kMaxPictureTilesPerSide; ++side)
        {
            tiles = PictureTiles::Cut(request.Width, request.Height, side, kPictureMargin);
            if (std::max(tiles.ViewWidth(), tiles.ViewHeight()) > kMaxPictureViewSide)
                continue;
            // With the last cut the governor decides what has to be left out, and WasReduced says it.
            if (request.TilesPerSide > 0 ||
                Renderer3D::CanAllocateReplacement(EstimateViewBytes(tiles.ViewWidth(), tiles.ViewHeight()), 0, 0))
                break;
            // Below the screen's own size a smaller view saves little beside its shadow maps.
            if (tiles.CellWidth <= 1024)
                break;
        }

        // The scene's own settings: between frames the active view holds those, not the override's.
        PostProcessSettings post = Renderer3D::GetPostProcessSettings();
        look->ApplyTo(post, request.Height);
        if (post.AutoExposureEnabled)
        {
            // The exposure the player sees, for every tile. The picture's view would measure its own
            // from its first frame and keep it, since time stands still; and each tile another one.
            const auto luminance = Renderer3D::ReadAdaptedLuminance();
            if (!luminance)
                return refuse("the brightness of the view is not known yet");
            post.Exposure = AutoExposure::ComputeExposure(*luminance, post.AutoExposureCompensation, post.AutoExposureMinExposure, post.AutoExposureMaxExposure);
            post.AutoExposureEnabled = false;
        }
        // The picture has its own resolution; nothing is reconstructed from a smaller one.
        post.Upscale = UpscaleMode::Off;
        // The file has eight bits: on an HDR display too its highlights roll off as SDR's do.
        post.ComposeForSdr = true;

        // First, because it is what can fail for want of memory: nothing is held yet.
        m_Stitcher.emplace(tiles);
        const RenderViewId view = Renderer3D::CreateView({ tiles.ViewWidth(), tiles.ViewHeight(), FString("Picture") });
        if (view.IsMain())
        {
            m_Stitcher.reset();
            return refuse("the renderer could not make a view for it");
        }
        {
            const Renderer3D::ScopedView scope(view);
            Renderer3D::GetPostProcessSettings() = post;
        }

        m_Scene = Ref<Scene>(&scene);
        m_Look = *look;
        m_Request = request;
        m_Request.SettleFrames = std::max(request.SettleFrames, 1u);
        m_Tiles = tiles;
        m_View = view;
        m_Failure = FString();
        m_Tile = 0;
        m_Reduced = false;
        // Every tile shows one instant: the scene stands still, and so does the time that wind,
        // clouds and falling snow are drawn from.
        m_WasPaused = scene.IsPaused();
        scene.SetPaused(true);
        m_MockTimeBefore = Time::HasMockTime() ? std::optional(Time::GetMockTime()) : std::nullopt;
        Time::SetMockTime(Time::GetTime());
        OLO_CORE_INFO("[Picture] {} x {} in {} tile(s) of {} x {}", tiles.Width, tiles.Height, tiles.Count(), tiles.ViewWidth(), tiles.ViewHeight());
        m_Drawn = 0;
        m_Missed = 0;
        m_ViewFrames = m_LastViewFrames = Renderer3D::GetViewInfo(view).FramesRendered;
        AskForTile();
        return true;
    }

    u32 ScenePictureCapture::FramesFor(const u32 tile) const
    {
        return tile == 0 ? 2 * m_Request.SettleFrames : m_Request.SettleFrames;
    }

    f32 ScenePictureCapture::Progress() const
    {
        if (!m_Stitcher)
            return 0.0f;
        const f32 tile = m_Stitcher->IsComplete() ? 0.0f : static_cast<f32>(m_Drawn) / static_cast<f32>(FramesFor(m_Tile));
        return std::min(1.0f, (static_cast<f32>(m_Tile) + tile) / static_cast<f32>(m_Tiles.Count()));
    }

    void ScenePictureCapture::AskForTile()
    {
        const u32 column = m_Tile % m_Tiles.Columns;
        const u32 row = m_Tile / m_Tiles.Columns;
        Scene::SceneViewRequest request;
        request.View = m_View;
        request.CameraTransform = m_Look.CameraTransform(*m_Scene);
        const glm::mat4 whole = m_Look.Projection(static_cast<f32>(m_Tiles.Width) / static_cast<f32>(m_Tiles.Height));
        request.Projection = m_Tiles.Projection(column, row, whole);
        request.ShadowFitProjection = whole;
        // The tone map's dither continues across the tiles: it is drawn at the pixel's place in the
        // whole picture, counted in rows the way the view's own are (gl_FragCoord matches them).
        {
            const f32 left = static_cast<f32>(column * m_Tiles.CellWidth) - static_cast<f32>(m_Tiles.Margin);
            const f32 top = static_cast<f32>(row * m_Tiles.CellHeight) - static_cast<f32>(m_Tiles.Margin);
            const f32 bottom = static_cast<f32>(m_Tiles.Height) - top - static_cast<f32>(m_Tiles.ViewHeight());
            const Renderer3D::ScopedView scope(m_View);
            Renderer3D::GetPostProcessSettings().DitherOrigin = { left, RHI::RenderTargetRowsAreBottomUp() ? bottom : top };
        }
        request.NearClip = m_Look.NearClip;
        request.FarClip = m_Look.FarClip;
        m_Scene->RequestAdditionalView(request);
    }

    void ScenePictureCapture::Fail(const std::string_view reason)
    {
        OLO_CORE_ERROR("[Picture] {}", reason);
        m_Failure = FString(reason);
    }

    void ScenePictureCapture::FrameDrawn()
    {
        if (!IsRunning())
            return;
        const auto info = Renderer3D::GetViewInfo(m_View);
        // The last frame may not have drawn the scene, at any point of the picture; ask again,
        // but not for ever.
        if (info.FramesRendered == m_LastViewFrames)
        {
            if (++m_Missed > kPictureMissedFrames)
                return Fail("the scene stopped drawing the picture");
            return AskForTile();
        }
        m_Missed = 0;
        m_LastViewFrames = info.FramesRendered;
        m_Drawn = static_cast<u32>(info.FramesRendered - m_ViewFrames);
        if (m_Drawn < FramesFor(m_Tile))
            return AskForTile();

        // This is the frame that is kept, so what the governor left out of it is missing.
        m_Reduced = m_Reduced || IsViewReduced(Renderer3D::GetMemoryAdmission(), m_View);
        TArray<u8> pixels;
        pixels.SetNumUninitialized(static_cast<i32>(m_Tiles.ViewWidth() * m_Tiles.ViewHeight() * 4));
        {
            const Renderer3D::ScopedView scope(m_View);
            const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            if (!target || target->GetSpecification().Width != m_Tiles.ViewWidth() || target->GetSpecification().Height != m_Tiles.ViewHeight())
                return Fail("the picture's frame is not there, or not of the size asked for");
            if (!RenderCommand::ReadTextureImage(target->GetColorAttachmentHandle(0), 0, RHI::Format::RGBA8UNorm, static_cast<sizet>(pixels.Num()), pixels.GetData()))
                return Fail("the picture could not be read back from the graphics card");
            // The next tile looks elsewhere: nothing accumulated here belongs to it.
            Renderer3D::ResetFrameCamera();
        }
        if (!m_Stitcher->Add(BytesOf(pixels), RHI::RenderTargetRowsAreBottomUp()))
            return Fail("a tile does not fit the picture");
        ++m_Tile;
        m_Drawn = 0;
        m_ViewFrames = info.FramesRendered;
        if (!m_Stitcher->IsComplete())
            AskForTile();
    }

    TArray<u8> ScenePictureCapture::Take()
    {
        OLO_CORE_ASSERT(IsFinished(), "ScenePictureCapture::Take without a finished picture");
        return IsFinished() ? m_Stitcher->Take() : TArray<u8>{};
    }

    void ScenePictureCapture::End()
    {
        if (!m_Scene)
            return;
        if (m_MockTimeBefore)
            Time::SetMockTime(*m_MockTimeBefore);
        else
            Time::ClearMockTime();
        m_MockTimeBefore.reset();
        if (!m_WasPaused)
            m_Scene->SetPaused(false);
        if (Renderer3D::CanDestroyView(m_View))
            Renderer3D::DestroyView(m_View);
        else
            OLO_CORE_ERROR("[Picture] The picture's view could not be released");
        m_View = {};
        m_Stitcher.reset();
        m_Tile = 0;
        m_Drawn = 0;
        m_Scene.Reset();
    }
} // namespace OloEngine
