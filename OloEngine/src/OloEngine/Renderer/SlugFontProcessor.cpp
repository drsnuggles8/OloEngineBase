#include "OloEnginePCH.h"
#include "SlugFontProcessor.h"

#include "OloEngine/Renderer/RenderCommand.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace OloEngine
{
    namespace
    {
        constexpr u32 kRowWidth = SlugFontProcessor::kBandTextureWidth;

        // Where a run of `runLength` texels starts when `texelCount` are taken: on a
        // fresh row if it would cross the end of the current one. The shader steps
        // through a run by adding to x, and a fetch past the last column reads
        // nothing.
        [[nodiscard]] u32 StartOfRun(u32 texelCount, u32 runLength)
        {
            const u32 column = texelCount % kRowWidth;
            return column + runLength > kRowWidth ? texelCount + kRowWidth - column : texelCount;
        }

        // A curve's extent along the axis the bands divide, and its far end along the
        // other one, where the rays are cast.
        struct CurveSpan
        {
            f32 Min;
            f32 Max;
            f32 RayMax;
        };

        // One list of curve indices per band.
        using BandLists = TArray<TArray<u32>>;

        [[nodiscard]] BandLists ListCurvesByBand(const TArray<CurveSpan>& spans, f32 boundsMin, f32 boundsSize, u32 bandCount, f32 epsilon)
        {
            const f32 bandSize = boundsSize / static_cast<f32>(bandCount);
            BandLists lists(bandCount);
            for (u32 band = 0; band < bandCount; ++band)
            {
                const f32 bandMin = boundsMin + static_cast<f32>(band) * bandSize - epsilon;
                const f32 bandMax = boundsMin + static_cast<f32>(band + 1) * bandSize + epsilon;
                for (u32 i = 0; i < static_cast<u32>(spans.Num()); ++i)
                {
                    const CurveSpan& span = spans[i];
                    // A straight line along the rays adds nothing to their winding.
                    const bool alongRays = span.Max - span.Min < 1e-6f;
                    if (!alongRays && span.Max >= bandMin && span.Min <= bandMax)
                    {
                        lists[band].Add(i);
                    }
                }

                // Farthest first, so the shader can stop at the first curve behind it.
                std::ranges::sort(lists[band],
                                  [&spans](u32 a, u32 b)
                                  { return spans[a].RayMax > spans[b].RayMax; });
            }
            return lists;
        }

        // Whether every list fits in one row and starts within reach of its header's
        // 16-bit offset, for a glyph appended after `texelCount` texels.
        [[nodiscard]] bool BandsFit(u32 texelCount, const BandLists& hbands, const BandLists& vbands)
        {
            const auto headerCount = static_cast<u32>(hbands.Num() + vbands.Num());
            const u32 headerStart = StartOfRun(texelCount, headerCount);
            u32 end = headerStart + headerCount;
            for (const BandLists* lists : { &hbands, &vbands })
            {
                for (const auto& list : *lists)
                {
                    const auto length = static_cast<u32>(list.Num());
                    const u32 start = StartOfRun(end, length);
                    if (length > kRowWidth || start - headerStart > std::numeric_limits<u16>::max())
                    {
                        return false;
                    }
                    end = start + length;
                }
            }
            return true;
        }
    } // namespace

    // -------------------------------------------------------------------------
    // Curve extraction from stb_truetype glyph shapes
    // -------------------------------------------------------------------------

    SlugFontProcessor::GlyphCurveData SlugFontProcessor::ExtractCurves(
        const stbtt_fontinfo& fontInfo, int glyphIndex, f32 emScale)
    {
        GlyphCurveData result;

        stbtt_vertex* vertices = nullptr;
        const int vertexCount = stbtt_GetGlyphShape(&fontInfo, glyphIndex, &vertices);
        if (vertexCount <= 0 || !vertices)
        {
            return result;
        }

        glm::vec2 contourStart{};
        glm::vec2 currentPos{};
        bool inContour = false;

        auto addLineCurve = [&result](glm::vec2 from, glm::vec2 to)
        {
            // Convert line to degenerate quadratic: control point at midpoint.
            SlugCurve curve;
            curve.P1 = from;
            curve.P2 = (from + to) * 0.5f;
            curve.P3 = to;
            result.Curves.Add(curve);
        };

        auto addQuadCurve = [&result](glm::vec2 from, glm::vec2 ctrl, glm::vec2 to)
        {
            SlugCurve curve;
            curve.P1 = from;
            curve.P2 = ctrl;
            curve.P3 = to;
            result.Curves.Add(curve);
        };

        auto addCubicAsTwoQuadratics = [&addQuadCurve](glm::vec2 p0, glm::vec2 p1, glm::vec2 p2, glm::vec2 p3)
        {
            // Split cubic at t=0.5 using de Casteljau, then approximate each half.
            auto q01 = (p0 + p1) * 0.5f;
            auto q12 = (p1 + p2) * 0.5f;
            auto q23 = (p2 + p3) * 0.5f;
            auto q012 = (q01 + q12) * 0.5f;
            auto q123 = (q12 + q23) * 0.5f;
            auto mid = (q012 + q123) * 0.5f;

            // Left half: cubic (p0, q01, q012, mid) → quadratic with ctrl = (-p0 + 3*q01 + 3*q012 - mid) / 4
            // Simplified: the best single-quadratic fit for a short cubic has ctrl ≈ (3*c1 + 3*c2 - start - end) / 4
            auto ctrlL = (-p0 + 3.0f * q01 + 3.0f * q012 - mid) * 0.25f;
            addQuadCurve(p0, ctrlL, mid);

            auto ctrlR = (-mid + 3.0f * q123 + 3.0f * q23 - p3) * 0.25f;
            addQuadCurve(mid, ctrlR, p3);
        };

        for (int i = 0; i < vertexCount; ++i)
        {
            const auto& v = vertices[i];
            auto pos = glm::vec2(static_cast<f32>(v.x) * emScale, static_cast<f32>(v.y) * emScale);

            switch (v.type)
            {
                case STBTT_vmove:
                {
                    // Close previous contour if open.
                    if (inContour && result.Curves.Num() > result.ContourStarts.Last())
                    {
                        // Close with a line from current position back to contour start.
                        if (glm::length(currentPos - contourStart) > 1e-6f)
                        {
                            addLineCurve(currentPos, contourStart);
                        }
                    }
                    // Start new contour.
                    result.ContourStarts.Add(static_cast<u32>(result.Curves.Num()));
                    contourStart = pos;
                    currentPos = pos;
                    inContour = true;
                    break;
                }
                case STBTT_vline:
                {
                    if (inContour)
                    {
                        addLineCurve(currentPos, pos);
                        currentPos = pos;
                    }
                    break;
                }
                case STBTT_vcurve:
                {
                    if (inContour)
                    {
                        auto ctrl = glm::vec2(static_cast<f32>(v.cx) * emScale, static_cast<f32>(v.cy) * emScale);
                        addQuadCurve(currentPos, ctrl, pos);
                        currentPos = pos;
                    }
                    break;
                }
                case STBTT_vcubic:
                {
                    if (inContour)
                    {
                        auto c1 = glm::vec2(static_cast<f32>(v.cx) * emScale, static_cast<f32>(v.cy) * emScale);
                        auto c2 = glm::vec2(static_cast<f32>(v.cx1) * emScale, static_cast<f32>(v.cy1) * emScale);
                        addCubicAsTwoQuadratics(currentPos, c1, c2, pos);
                        currentPos = pos;
                    }
                    break;
                }
                default:
                    break;
            }
        }

        // Close the last contour.
        if (inContour && !result.ContourStarts.IsEmpty() && result.Curves.Num() > result.ContourStarts.Last())
        {
            if (glm::length(currentPos - contourStart) > 1e-6f)
            {
                addLineCurve(currentPos, contourStart);
            }
        }

        result.ContourCount = static_cast<u32>(result.ContourStarts.Num());

        stbtt_FreeShape(&fontInfo, vertices);
        return result;
    }

    // -------------------------------------------------------------------------
    // Curve texture packing
    // -------------------------------------------------------------------------

    SlugFontProcessor::CurvePackResult SlugFontProcessor::PackCurves(
        const GlyphCurveData& curves, TArray<f32>& curveTexelData, u32& curveTexelCount)
    {
        CurvePackResult result;
        auto curveCount = curves.Curves.Num();
        result.CurveLocations.SetNum(curveCount, EAllowShrinking::No);

        if (curveCount == 0)
        {
            return result;
        }

        // Pack curves contour-by-contour with endpoint sharing.
        // Within a contour, consecutive curves share the endpoint texel:
        //   Curve i: texels [loc, loc+1]
        //   Curve i+1: texels [loc+1, loc+2] (because P3 of curve i = P1 of curve i+1)
        //
        // Across contours, no sharing — each contour starts fresh.

        for (u32 contourIdx = 0; contourIdx < curves.ContourCount; ++contourIdx)
        {
            auto contourStart = curves.ContourStarts[contourIdx];
            auto contourEnd = (contourIdx + 1 < curves.ContourCount)
                                  ? curves.ContourStarts[contourIdx + 1]
                                  : static_cast<u32>(curveCount);
            auto contourCurveCount = contourEnd - contourStart;
            if (contourCurveCount == 0)
            {
                continue;
            }

            // First curve in contour gets a full 2-texel allocation.
            // Each subsequent curve in the contour reuses the previous endpoint texel.
            // Total texels for this contour: contourCurveCount + 1

            auto contourTexels = contourCurveCount + 1;
            if (contourTexels > kBandTextureWidth)
            {
                OLO_CORE_ERROR("SlugFontProcessor::PackCurves: contour {} has {} texels, exceeds row width {}", contourIdx, contourTexels, kBandTextureWidth);
                result.Valid = false;
                return result;
            }
            curveTexelCount = StartOfRun(curveTexelCount, contourTexels);
            curveTexelData.SetNumZeroed(static_cast<sizet>(curveTexelCount) * 4, EAllowShrinking::No);

            for (u32 localIdx = 0; localIdx < contourCurveCount; ++localIdx)
            {
                auto curveIdx = contourStart + localIdx;
                const auto& curve = curves.Curves[curveIdx];

                if (localIdx == 0)
                {
                    // First texel: (P1.x, P1.y, P2.x, P2.y)
                    auto texelY = curveTexelCount / kBandTextureWidth;
                    if (texelY > std::numeric_limits<u16>::max())
                    {
                        OLO_CORE_ERROR("SlugFontProcessor::PackCurves: curve texelY {} exceeds u16 max", texelY);
                        result.Valid = false;
                        return result;
                    }
                    auto texelX = static_cast<u16>(curveTexelCount % kBandTextureWidth);
                    result.CurveLocations[curveIdx] = { texelX, static_cast<u16>(texelY) };

                    curveTexelData.Add(curve.P1.x);
                    curveTexelData.Add(curve.P1.y);
                    curveTexelData.Add(curve.P2.x);
                    curveTexelData.Add(curve.P2.y);
                    ++curveTexelCount;
                }
                else
                {
                    // Shared texel: the previous curve's P3 texel is this curve's first texel.
                    // That shared texel is at index (curveTexelCount - 1), written by the
                    // previous iteration's second-texel step.
                    auto sharedTexelIdx = curveTexelCount - 1;
                    auto sharedTexelY = sharedTexelIdx / kBandTextureWidth;
                    if (sharedTexelY > std::numeric_limits<u16>::max())
                    {
                        OLO_CORE_ERROR("SlugFontProcessor::PackCurves: shared texelY {} exceeds u16 max", sharedTexelY);
                        result.Valid = false;
                        return result;
                    }
                    auto texelX = static_cast<u16>(sharedTexelIdx % kBandTextureWidth);
                    result.CurveLocations[curveIdx] = { texelX, static_cast<u16>(sharedTexelY) };

                    // The shared texel format is (P1.x, P1.y, P2.x, P2.y) where
                    // P1 = P3 of previous curve. Overwrite zw with this curve's P2.
                    auto sharedTexelDataIdx = static_cast<sizet>(sharedTexelIdx) * 4;
                    curveTexelData[sharedTexelDataIdx + 2] = curve.P2.x;
                    curveTexelData[sharedTexelDataIdx + 3] = curve.P2.y;
                }

                // Second texel for this curve: (P3.x, P3.y, 0, 0)
                // If there's a next curve in this contour, the zw will be overwritten with its P2.
                curveTexelData.Add(curve.P3.x);
                curveTexelData.Add(curve.P3.y);
                curveTexelData.Add(0.0f); // placeholder for next curve's P2.x
                curveTexelData.Add(0.0f); // placeholder for next curve's P2.y
                ++curveTexelCount;
            }
        }

        return result;
    }

    // -------------------------------------------------------------------------
    // Band computation and packing
    // -------------------------------------------------------------------------

    SlugGlyphRenderData SlugFontProcessor::BuildBands(
        const GlyphCurveData& curves,
        const CurvePackResult& curveLocations,
        const SlugGlyphData& glyphMetrics,
        TArray<u16>& bandTexelData,
        u32& bandTexelCount)
    {
        const auto curveCount = curves.Curves.Num();
        if (curveCount == 0)
        {
            return {};
        }

        // Validate glyph metrics — reject NaN/Inf/degenerate bounds.
        const f32 boundsLeft = glyphMetrics.PlaneBoundsLeft;
        const f32 boundsBottom = glyphMetrics.PlaneBoundsBottom;
        const f32 boundsRight = glyphMetrics.PlaneBoundsRight;
        const f32 boundsTop = glyphMetrics.PlaneBoundsTop;

        if (!std::isfinite(boundsLeft) || !std::isfinite(boundsBottom) || !std::isfinite(boundsRight) || !std::isfinite(boundsTop))
        {
            return {};
        }

        if (boundsRight <= boundsLeft || boundsTop <= boundsBottom)
        {
            return {};
        }

        const f32 boundsWidth = boundsRight - boundsLeft;
        const f32 boundsHeight = boundsTop - boundsBottom;

        // Horizontal bands divide y and cast rays along x; vertical bands the reverse.
        TArray<CurveSpan> hspans(curveCount);
        TArray<CurveSpan> vspans(curveCount);
        for (sizet i = 0; i < curveCount; ++i)
        {
            const auto& c = curves.Curves[i];
            const glm::vec2 low = glm::min(c.P1, glm::min(c.P2, c.P3));
            const glm::vec2 high = glm::max(c.P1, glm::max(c.P2, c.P3));
            hspans[i] = { low.y, high.y, high.x };
            vspans[i] = { low.x, high.x, high.y };
        }
        const auto listHbands = [&](u32 count)
        { return ListCurvesByBand(hspans, boundsBottom, boundsHeight, count, kBandEpsilon); };
        const auto listVbands = [&](u32 count)
        { return ListCurvesByBand(vspans, boundsLeft, boundsWidth, count, kBandEpsilon); };

        // Choose band counts: sqrt of curve count, clamped to [1, 16].
        const auto sqrtCurves = static_cast<u32>(std::ceil(std::sqrt(static_cast<f64>(curveCount))));
        const u32 maxBandCount = std::clamp(sqrtCurves, 1u, 16u);
        BandLists hbandCurves = listHbands(maxBandCount);
        BandLists vbandCurves = listVbands(maxBandCount);
        if (!BandsFit(bandTexelCount, hbandCurves, vbandCurves))
        {
            // Too big for its list offsets. A curve is listed in every band it
            // crosses, so fewer bands take less room: slower to draw, but drawn.
            // Take the most bands that fit. One band each way always does, up to
            // a row's width of curves.
            TArray<BandLists> hbandsByCount;
            TArray<BandLists> vbandsByCount;
            for (u32 count = 1; count <= maxBandCount; ++count)
            {
                hbandsByCount.Add(listHbands(count));
                vbandsByCount.Add(listVbands(count));
            }
            bool found = false;
            for (u32 total = 2 * maxBandCount - 1; total >= 2 && !found; --total)
            {
                const u32 fewestHbands = total > maxBandCount ? total - maxBandCount : 1;
                const u32 mostHbands = std::min(total - 1, maxBandCount);
                for (u32 hcount = fewestHbands; hcount <= mostHbands && !found; ++hcount)
                {
                    found = BandsFit(bandTexelCount, hbandsByCount[hcount - 1], vbandsByCount[total - hcount - 1]);
                    if (found)
                    {
                        hbandCurves = hbandsByCount[hcount - 1];
                        vbandCurves = vbandsByCount[total - hcount - 1];
                    }
                }
            }
            if (!found)
            {
                OLO_CORE_ERROR("SlugFontProcessor::BuildBands: a glyph with {} curves does not fit the band texture", curveCount);
                return {};
            }
        }
        const auto hbandCount = static_cast<u32>(hbandCurves.Num());
        const auto vbandCount = static_cast<u32>(vbandCurves.Num());

        // --- Pack into band texture ---
        // Layout from glyphLoc:
        //   [0 .. hbandCount-1]                     : hband headers
        //   [hbandCount .. hbandCount+vbandCount-1]  : vband headers
        //   [hbandCount+vbandCount .. end]           : curve lists

        // Reserve space for headers (will fill in later).
        auto totalHeaders = hbandCount + vbandCount;
        bandTexelCount = StartOfRun(bandTexelCount, totalHeaders);

        // Record glyph location in band texture (after possible alignment).
        SlugGlyphRenderData renderData;
        renderData.BandTextureX = bandTexelCount % kBandTextureWidth;
        renderData.BandTextureY = bandTexelCount / kBandTextureWidth;
        renderData.HBandCount = hbandCount;
        renderData.VBandCount = vbandCount;

        // Compute band transform.
        renderData.BandScaleX = static_cast<f32>(vbandCount) / boundsWidth;
        renderData.BandScaleY = static_cast<f32>(hbandCount) / boundsHeight;
        renderData.BandOffsetX = -boundsLeft * renderData.BandScaleX;
        renderData.BandOffsetY = -boundsBottom * renderData.BandScaleY;

        auto headerStart = bandTexelCount;
        bandTexelCount += totalHeaders;

        // Ensure band texel data has enough room for headers (each header = 2 u16s = 1 RG16UI texel).
        bandTexelData.SetNumZeroed(static_cast<sizet>(bandTexelCount) * 2, EAllowShrinking::No);

        // Append one direction's curve lists and fill in their headers.
        const auto packLists = [&](const BandLists& lists, u32 firstHeader)
        {
            for (u32 band = 0; band < static_cast<u32>(lists.Num()); ++band)
            {
                const auto& bandCurves = lists[band];
                const auto listLength = static_cast<u32>(bandCurves.Num());
                const u32 listStart = StartOfRun(bandTexelCount, listLength);
                bandTexelCount = listStart + listLength;
                bandTexelData.SetNumZeroed(static_cast<sizet>(bandTexelCount) * 2, EAllowShrinking::No);
                for (u32 i = 0; i < listLength; ++i)
                {
                    const auto& loc = curveLocations.CurveLocations[bandCurves[i]];
                    const auto dataIdx = static_cast<sizet>(listStart + i) * 2;
                    bandTexelData[dataIdx] = loc.X;     // curve texture x
                    bandTexelData[dataIdx + 1] = loc.Y; // curve texture y
                }

                // Header: (curveCount, offset to curve list, relative to glyphLoc).
                const auto headerDataIdx = static_cast<sizet>(headerStart + firstHeader + band) * 2;
                bandTexelData[headerDataIdx] = static_cast<u16>(listLength);
                bandTexelData[headerDataIdx + 1] = static_cast<u16>(listStart - headerStart);
            }
        };
        packLists(hbandCurves, 0);
        packLists(vbandCurves, hbandCount);

        return renderData;
    }

    // -------------------------------------------------------------------------
    // Main processing entry point
    // -------------------------------------------------------------------------

    void SlugFontProcessor::Process(const stbtt_fontinfo& fontInfo, f32 emScale, SlugFontData& fontData)
    {
        Pack(fontInfo, emScale, fontData);

        // Headless harnesses (Functional tests, asset preprocessors) load fonts
        // for their metrics and glyph data without ever rendering them. With no
        // device the packed texels stay on the SlugFontData, and
        // EnsureGpuTextures() uploads them on the first render that has one.
        // Without this, a font first loaded headless (e.g. Font::GetDefault()
        // from a metrics-only unit test) would be cached as permanently
        // textureless and silently drop its text on every later render (issue
        // #520).
        EnsureGpuTextures(fontData);
        if (fontData.GpuUploadPending)
        {
            OLO_CORE_TRACE("SlugFontProcessor: no GPU device — deferring curve/band texture upload for lazy creation on first render.");
        }
    }

    void SlugFontProcessor::Pack(const stbtt_fontinfo& fontInfo, f32 emScale, SlugFontData& fontData)
    {
        if (!std::isfinite(emScale) || std::abs(emScale) < 1e-12f)
        {
            OLO_CORE_ERROR("SlugFontProcessor::Pack: invalid emScale {}", emScale);
            return;
        }

        // Accumulate curve and band data across all glyphs.
        TArray<f32> curveTexelData; // RGBA16F texels (4 floats each)
        TArray<u16> bandTexelData;  // RG16UI texels (2 u16s each)
        u32 curveTexelCount = 0;
        u32 bandTexelCount = 0;

        // Reserve reasonable initial capacity.
        curveTexelData.Reserve(4096 * 4);
        bandTexelData.Reserve(8192 * 2);

        u32 processedGlyphs = 0;

        for (auto& [codepoint, glyphData] : fontData.Glyphs)
        {
            // Reset glyph render state before processing.
            glyphData.RenderData = SlugGlyphRenderData{};
            glyphData.HasCurves = false;

            const int glyphIndex = stbtt_FindGlyphIndex(&fontInfo, static_cast<int>(codepoint));
            if (glyphIndex == 0 && codepoint != ' ')
            {
                continue;
            }

            // Skip space and other whitespace characters — they have no outlines.
            if (codepoint == ' ' || codepoint == '\t' || codepoint == '\n' || codepoint == '\r')
            {
                continue;
            }

            auto curves = ExtractCurves(fontInfo, glyphIndex, emScale);
            if (curves.Curves.IsEmpty())
            {
                continue;
            }

            auto curveLocations = PackCurves(curves, curveTexelData, curveTexelCount);
            if (!curveLocations.Valid)
            {
                continue;
            }
            auto renderData = BuildBands(curves, curveLocations, glyphData, bandTexelData, bandTexelCount);

            // Only mark the glyph as having curves if BuildBands returned valid data.
            if (renderData.HBandCount > 0 && renderData.VBandCount > 0)
            {
                glyphData.RenderData = renderData;
                glyphData.HasCurves = true;
                ++processedGlyphs;
            }
        }

        // Compute final texture dimensions and pad the packed texel buffers up
        // to a full width*height block, ready to upload.
        u32 curveWidth = 0;
        u32 curveHeight = 0;
        if (curveTexelCount > 0)
        {
            curveWidth = std::min(curveTexelCount, kBandTextureWidth);
            curveHeight = (curveTexelCount + kBandTextureWidth - 1) / kBandTextureWidth;
            auto totalTexels = static_cast<sizet>(curveWidth) * curveHeight;
            curveTexelData.SetNumZeroed(totalTexels * 4, EAllowShrinking::No); // RGBA16F: 4 floats/texel
        }

        u32 bandWidth = 0;
        u32 bandHeight = 0;
        if (bandTexelCount > 0)
        {
            bandWidth = std::min(bandTexelCount, kBandTextureWidth);
            bandHeight = (bandTexelCount + kBandTextureWidth - 1) / kBandTextureWidth;
            auto totalTexels = static_cast<sizet>(bandWidth) * bandHeight;
            bandTexelData.SetNumZeroed(totalTexels * 2, EAllowShrinking::No); // RG16UI: 2 u16s/texel
        }

        if (curveWidth > 0 || bandWidth > 0)
        {
            fontData.GpuUploadPending = true;
            fontData.PendingCurveTexels = std::move(curveTexelData);
            fontData.PendingCurveWidth = curveWidth;
            fontData.PendingCurveHeight = curveHeight;
            fontData.PendingBandTexels = std::move(bandTexelData);
            fontData.PendingBandWidth = bandWidth;
            fontData.PendingBandHeight = bandHeight;
        }

        OLO_CORE_INFO("SlugFontProcessor: processed {} glyphs, {} curve texels, {} band texels",
                      processedGlyphs, curveTexelCount, bandTexelCount);
    }

    // -------------------------------------------------------------------------
    // GPU upload
    // -------------------------------------------------------------------------

    void SlugFontProcessor::EnsureGpuTextures(SlugFontData& fontData)
    {
        if (!fontData.GpuUploadPending)
        {
            return;
        }

        // Texture2D::Create without a device segfaults inside the backend rather
        // than raising an error, so ask first (the backend-neutral check, issue
        // #691). Still none: leave the data pending for a later attempt.
        if (!RenderCommand::IsDeviceAvailable())
        {
            return;
        }

        if (fontData.PendingCurveWidth > 0 && fontData.PendingCurveHeight > 0)
        {
            TextureSpecification curveSpec;
            curveSpec.Width = fontData.PendingCurveWidth;
            curveSpec.Height = fontData.PendingCurveHeight;
            curveSpec.Format = ImageFormat::RGBA16F;
            curveSpec.GenerateMips = false;
            fontData.CurveTexture = Texture2D::Create(curveSpec);
            fontData.CurveTexture->SetData(fontData.PendingCurveTexels.GetData(),
                                           static_cast<u32>(fontData.PendingCurveTexels.Num() * sizeof(f32)));
        }

        if (fontData.PendingBandWidth > 0 && fontData.PendingBandHeight > 0)
        {
            TextureSpecification bandSpec;
            bandSpec.Width = fontData.PendingBandWidth;
            bandSpec.Height = fontData.PendingBandHeight;
            bandSpec.Format = ImageFormat::RG16UI;
            bandSpec.GenerateMips = false;
            fontData.BandTexture = Texture2D::Create(bandSpec);
            fontData.BandTexture->SetData(fontData.PendingBandTexels.GetData(),
                                          static_cast<u32>(fontData.PendingBandTexels.Num() * sizeof(u16)));
        }

        // Font is now renderable — free the retained CPU copies and clear the flag.
        fontData.PendingCurveTexels = TArray<f32>{};
        fontData.PendingBandTexels = TArray<u16>{};
        fontData.PendingCurveWidth = fontData.PendingCurveHeight = 0;
        fontData.PendingBandWidth = fontData.PendingBandHeight = 0;
        fontData.GpuUploadPending = false;
    }

} // namespace OloEngine
