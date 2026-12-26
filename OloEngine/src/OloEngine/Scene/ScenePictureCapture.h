#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/RenderView.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"

#include <glm/glm.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>

// Pictures of a running scene at any size, drawn offscreen in a view of their own (ADR 0026): the
// window, its size and the display mode are never touched. A picture too large for one view is
// drawn as tiles, each with a margin round it, and put together.
namespace OloEngine
{
    class Scene;
    struct MemoryAdmissionSnapshot;

    // How a picture is cut. Every tile's view has one size: its cell and a margin on each side,
    // which effects that read their neighbourhood (ambient occlusion, bloom, blur) fill from.
    struct PictureTiles
    {
        u32 Width = 0;
        u32 Height = 0;
        u32 Columns = 1;
        u32 Rows = 1;
        u32 CellWidth = 0;
        u32 CellHeight = 0;
        u32 Margin = 0;

        [[nodiscard]] u32 Count() const
        {
            return Columns * Rows;
        }
        [[nodiscard]] u32 ViewWidth() const
        {
            return CellWidth + 2 * Margin;
        }
        [[nodiscard]] u32 ViewHeight() const
        {
            return CellHeight + 2 * Margin;
        }

        // `perSide` columns and rows; one tile has no margin.
        [[nodiscard]] static PictureTiles Cut(u32 width, u32 height, u32 perSide, u32 margin);
        // What the view of a tile shows, from the projection of the whole picture.
        [[nodiscard]] glm::mat4 Projection(u32 column, u32 row, const glm::mat4& whole) const;
    };

    // Puts the tiles of one picture together: row by row from the top, each row from the left.
    // Neighbours are faded into each other across half of their margins, so what differs a little
    // between two views (a shadow map fitted to another frustum) shows no line.
    class PictureStitcher
    {
      public:
        explicit PictureStitcher(const PictureTiles& tiles);
        // The next tile's view, RGBA. `bottomUp`: its first row is the lowest one. False for one
        // of another size, or one too many.
        [[nodiscard]] bool Add(std::span<const u8> rgba, bool bottomUp);
        [[nodiscard]] bool IsComplete() const
        {
            return m_Next == m_Tiles.Count();
        }
        // The picture, three bytes a pixel from the top left. Once complete.
        [[nodiscard]] TArray<u8> Take();

      private:
        void AddRowToPicture(u32 row);

        PictureTiles m_Tiles;
        u32 m_Next = 0;
        u32 m_Fade = 0;
        TArray<u8> m_Strip; // the current row of tiles, as wide as the picture
        TArray<u8> m_Picture;
    };

    // Takes one picture of a scene as its presentation override draws it. The host calls
    //
    //   Begin        between frames (it creates the view: a game-thread task, never while a scene
    //                draws). The scene stands still and the engine's time stops until End.
    //   FrameDrawn   after every rendered frame. Each tile is drawn for several frames, so that
    //                what is accumulated over time (anti-aliasing, indirect light) has settled.
    //   End          between frames, when IsRunning() is false: the view goes, and the scene and
    //                the time run on as before. The destructor does it too.
    class ScenePictureCapture
    {
      public:
        struct Request
        {
            u32 Width = 0;
            u32 Height = 0;
            // Frames each tile is drawn; the first one twice as many.
            u32 SettleFrames = 32;
            // The most tiles a side; 0 lets the device's free memory decide how few it can be.
            u32 TilesPerSide = 0;
        };

        ScenePictureCapture() = default;
        ~ScenePictureCapture();
        ScenePictureCapture(const ScenePictureCapture&) = delete;
        ScenePictureCapture& operator=(const ScenePictureCapture&) = delete;

        // False with the reason, changing nothing, when the picture cannot be taken.
        [[nodiscard]] bool Begin(Scene& scene, const Request& request, std::string& outReason);
        void FrameDrawn();
        void End();

        // Between a Begin that succeeded and the last tile or a failure.
        [[nodiscard]] bool IsRunning() const
        {
            return m_Stitcher.has_value() && m_Failure.IsEmpty() && !m_Stitcher->IsComplete();
        }
        [[nodiscard]] bool IsFinished() const
        {
            return m_Stitcher.has_value() && m_Failure.IsEmpty() && m_Stitcher->IsComplete();
        }
        // Why it stopped before the last tile; empty otherwise.
        [[nodiscard]] const FString& Failure() const
        {
            return m_Failure;
        }
        // 0 to 1.
        [[nodiscard]] f32 Progress() const;
        [[nodiscard]] const PictureTiles& Tiles() const
        {
            return m_Tiles;
        }
        // The memory governor left something out of a tile that is in the picture
        // (docs/guides/renderer-memory-budget.md), whether it was short of memory before or
        // only since: say so, it looks simpler than it should.
        [[nodiscard]] bool WasReduced() const
        {
            return m_Reduced;
        }
        // The finished picture (PictureStitcher::Take).
        [[nodiscard]] TArray<u8> Take();

        // Roughly what a view of this size holds in GPU memory. An estimate for choosing tiles;
        // the memory governor is what keeps the budget.
        [[nodiscard]] static u64 EstimateViewBytes(u32 width, u32 height);
        // Whether `admission` draws `view` with less than it asked for. Idle memory the governor
        // took back is not in the picture and does not count.
        [[nodiscard]] static bool IsViewReduced(const MemoryAdmissionSnapshot& admission, RenderViewId view);

      private:
        void AskForTile();
        void Fail(std::string_view reason);
        [[nodiscard]] u32 FramesFor(u32 tile) const;

        Ref<Scene> m_Scene;
        ScenePresentationOverride m_Look;
        Request m_Request;
        PictureTiles m_Tiles;
        std::optional<PictureStitcher> m_Stitcher;
        RenderViewId m_View{};
        FString m_Failure;
        u32 m_Tile = 0;
        u32 m_Drawn = 0;          // frames of this tile
        u32 m_Missed = 0;         // frames in a row in which the view was not drawn
        u64 m_ViewFrames = 0;     // the view's frames when this tile began
        u64 m_LastViewFrames = 0; // and at the last FrameDrawn
        bool m_Reduced = false;
        bool m_WasPaused = false;
        std::optional<f32> m_MockTimeBefore;
    };
} // namespace OloEngine
