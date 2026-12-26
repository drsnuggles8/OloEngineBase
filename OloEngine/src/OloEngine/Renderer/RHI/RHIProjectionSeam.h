#pragma once

// =============================================================================
// RHIProjectionSeam.h — the backend projection-convention seam (ADR 0011,
// issue #691, ADR item A8).
//
// The engine authors every projection in GL clip conventions (glm RH_NO:
// y up, z in [-1, 1]). Vulkan's fixed function wants y down and clip z in
// [0, w]. The DECIDED design (phase 1.4) bakes the difference into the
// GPU-VISIBLE matrices at upload time, at these two functions and nowhere
// else, so that every shader stays source-identical between the backends and
// CPU-side math (culling, picking, cascade fitting) keeps GL-convention
// matrices throughout.
//
// TWO functions, because uploaded matrices have two DIFFERENT consumers:
//
// 1. AdjustProjectionForBackend — for matrices the RASTERIZER consumes
//    (anything a vertex stage feeds to gl_Position: CameraUBO's
//    ViewProjection/Projection, the shadow camera, DDGI capture faces, sky
//    bakes, the asset-preview block). On Vulkan it premultiplies
//        F = | 1   0   0   0 |      row1' = -row1        (y flip)
//            | 0  -1   0   0 |      row2' = (row2+row3)/2 (z [-1,1] -> [0,1])
//            | 0   0  1/2 1/2 |
//            | 0   0   0   1 |
//    i.e. clip' = F * clip: y' = -y, z' = (z + w) / 2. The z half makes the
//    post-divide depth ((ndc+1)/2) EQUAL the value GL's default glDepthRange
//    stores — the depth buffer's CONTENTS match GL bit-for-bit, which is what
//    keeps every depth-READING shader unforked.
//
// 2. AdjustProjectionForShaderReconstruction — for matrices SHADER CODE
//    consumes arithmetically against uv/depth values (the
//    `ndc = vec3(uv*2-1, depth*2-1)` reconstruction family: MotionBlurUBO's
//    u_InverseViewProjection, the froxel fog InverseProjection, prev-frame
//    reprojection). On Vulkan it premultiplies Y = diag(1, -1, 1, 1) — the
//    y flip ONLY. The z half must NOT be applied here: the depth VALUES those
//    shaders read are GL-shaped by construction (see above), and the shader's
//    own `*2-1` / `*0.5+0.5` remaps already convert them; composing F's z
//    row on top double-applies the remap and reconstructs every non-far pixel
//    at the wrong depth. Only the ROW FLIP survives into sampled data (uv v=0
//    is the top row on Vulkan), so only the row flip belongs in the matrix.
//
// UPLOADED INVERSES are recomputed from the adjusted forward matrix —
// glm::inverse(AdjustProjectionForShaderReconstruction(m)) — never
// adjusted-after-inverting; AdjustedInverseForShaderReconstruction below is
// that composition spelled once. (On GL both functions are identity, so the
// recomputed inverse is bit-identical to inverting the input directly.)
//
// The winding half of the flip (A1): F mirrors the screen vertically, but
// this does NOT need a compensating winding swap, and adding one is a bug we
// already shipped once. Vulkan computes the facing determinant in FRAMEBUFFER
// coordinates, whose y points DOWN where GL's window y points UP; that
// inversion and the seam's clip-y negation compose to identity, so a triangle
// GL calls front-facing is front-facing here. VulkanPipelineBuilder therefore
// translates a recorded GL winding to the SAME VkFrontFace (see the long note
// at its vkCmdSetFrontFace call). Call sites never hand-flip winding either.
//
// KNOWN LIMIT (deliberate, documented for the later items): a
// DIRECTION-ADDRESSED capture (cubemap face bakes — SkyCubemapBake,
// IBLPrecompute, DDGI capture atlas) rasterizes with F like everything else,
// which stores each face row-flipped relative to the GL bake while cubemap
// direction->texel addressing is API-identical. Those passes are dormant on
// Vulkan in this batch; when their port lands (items 10-15), the face bases
// must compensate (or the bake target must flip at readback) — tracked in
// the notes, NOT solved by sprinkling extra flips at call sites.
// =============================================================================

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"

#include <glm/glm.hpp>

namespace OloEngine::RHI
{
    // Rasterizer-consumed projections (gl_Position path). Identity on GL;
    // clip' = F * clip (y flip + z [-1,1]->[0,1]) on Vulkan.
    [[nodiscard]] glm::mat4 AdjustProjectionForBackend(const glm::mat4& projection);

    // Shader-arithmetic-consumed projections (uv/depth reconstruction and
    // reprojection). Identity on GL; clip' = diag(1,-1,1,1) * clip on Vulkan.
    [[nodiscard]] glm::mat4 AdjustProjectionForShaderReconstruction(const glm::mat4& projection);

    // The uploaded-inverse form: glm::inverse(AdjustProjectionForShaderReconstruction(m)).
    // Spelled here so call sites cannot drift into inverting first.
    [[nodiscard]] glm::mat4 AdjustedInverseForShaderReconstruction(const glm::mat4& forward);

    // The KNOWN LIMIT above, closed for the passes that opt in (#691
    // item 15). A DIRECTION-ADDRESSED capture — a cubemap/atlas face bake whose
    // consumer addresses the result by DIRECTION, not by screen uv — wants the
    // z half of the seam and NOT the y half. The y flip exists so that a
    // SCREEN-space uv convention lines up; a face bake has no screen, and the
    // flip only costs it correctness: with it, each face lands ROW-MIRRORED
    // relative to the GL bake (memory row 0 is clip y = -w on BOTH backends, so
    // negating clip y negates which row a world point lands in) while
    // direction->texel addressing stays API-identical. The relight then reads
    // the wrong row of the right face.
    //
    // Applying only the z remap leaves the stored rows byte-identical to GL's
    // and still gives the depth buffer its GL-shaped contents. Identity on GL.
    //
    // NOT expressible by negating the face's UP vector: lookAt derives right =
    // cross(forward, up), so negating up flips the RIGHT axis too — a 180-degree
    // roll, not a mirror.
    //
    // Dropping the y flip also drops half of the facing composition, so a
    // capture that reads FACING must record CaptureFrontFaceForBackend's winding
    // (below) — and that includes a capture with culling disabled.
    [[nodiscard]] glm::mat4 AdjustCaptureProjectionForBackend(const glm::mat4& projection);

    // The FACING half of the capture flavour: the winding to record so that
    // fixed-function facing under AdjustCaptureProjectionForBackend — face
    // culling AND gl_FrontFacing — calls the same triangles front-facing as GL
    // does under `glWinding`. Identity on GL; the opposite winding on Vulkan.
    //
    // Why the capture flavour needs it and the screen flavour does not: Vulkan
    // evaluates facing with the opposite sign convention to GL over the same
    // numeric framebuffer coordinates. The screen seam's clip-y negation mirrors
    // those coordinates, and the two inversions cancel (the A1 note above, and
    // VulkanPipelineBuilder's vkCmdSetFrontFace note). The capture seam keeps
    // clip y, so only one inversion is left and every front face reads as a back
    // face.
    //
    // "Culling is disabled, so winding is inert" is the trap: gl_FrontFacing
    // still follows the winding. DDGI_Capture.glsl tags backface hits with it,
    // DDGI_Relocate.comp classifies a probe whose hits are more than a quarter
    // backfaces as in-wall (Inactive), and Inactive probes are never relit. With
    // the facing inverted on Vulkan, every probe of every volume went Inactive,
    // the irradiance atlas stayed zero, and the lit passes fell back to the
    // baked/ambient term — realtime GI silently absent, no error, no VUID.
    // Pinned by VulkanPassSuite.DdgiCaptureFrontFacingMatchesGlUnderTheCaptureSeam.
    [[nodiscard]] FrontFace CaptureFrontFaceForBackend(FrontFace glWinding);

    // The seam's third consumer: shader code that RASTERIZES BY HAND and has to
    // reproduce what fixed function would have done to ndc.z.
    //
    // The virtual-geometry compute software rasterizer (VirtualClusterRaster.comp)
    // projects with the SAME adjusted matrix the hardware path uses, then does its
    // own perspective divide and writes a window depth into the visibility buffer
    // that the resolve replays through gl_FragDepth. So it must apply exactly the
    // ndc.z -> window-depth mapping the fixed-function stage would have applied,
    // and that mapping is NOT the same on the two backends:
    //
    //   GL      ndc.z is [-1, 1] (glDepthRange 0..1)  ->  window = ndc.z * 0.5 + 0.5
    //   Vulkan  AdjustProjectionForBackend already mapped clip z to [0, w], so
    //           ndc.z IS the window depth                ->  window = ndc.z * 1 + 0
    //
    // Returned as (scale, bias) rather than branched on in the shader, so the GLSL
    // stays source-identical between backends like every other consumer of this
    // seam. Hard-coding GL's 0.5/0.5 (which the raster did until this existed)
    // compresses every software-rasterized depth into [0.5, 1] on Vulkan: the
    // software clusters then lose the depth test against the hardware-rasterized
    // ones almost everywhere, and the mesh renders in shredded fragments while
    // every CPU-side counter still reads correct.
    [[nodiscard]] glm::vec2 NdcToWindowDepthScaleBias();

    // The seam's fourth consumer, and the other half of the manual-rasterizer
    // problem: the SIGN a hand-computed window-space area determinant gives a
    // FRONT face.
    //
    // Fixed function needs no help here and the header's A1 note explains why --
    // Vulkan evaluates facing in FRAMEBUFFER coordinates, whose y points down
    // where GL's window y points up, and that inversion composes with the seam's
    // clip-y negation to identity, so a triangle GL calls front-facing is
    // front-facing on Vulkan too.
    //
    // A shader that computes the determinant ITSELF gets no such composition.
    // VirtualClusterRaster.comp builds its screen positions as
    // `(ndc.xy * 0.5 + 0.5) * viewport` from the ALREADY-ADJUSTED matrix, so on
    // Vulkan its y axis is the framebuffer's (down) while GL's is the window's
    // (up) -- one mirror, applied once, which negates the determinant. Only the
    // second inversion is present, so the two no longer cancel.
    //
    // Returns +1 on GL and -1 on Vulkan: a triangle is front-facing when
    // `signedArea * WindowSpaceFrontFaceSign() > 0`. Getting this wrong does not
    // blank the frame -- it culls the FRONT faces and keeps the back ones, so a
    // closed mesh still fills roughly its own silhouette and the damage reads as
    // missing patches and inside-out shading rather than as an obvious failure.
    //
    // NOTE this is the CULL sense only. The winding used to orient the edge
    // functions must stay derived from the raw signed area, or the interior test
    // inverts and the triangle stops covering anything.
    [[nodiscard]] f32 WindowSpaceFrontFaceSign();

    // From a position on the screen (0 to 1, in the texture's own row order) and a depth to view
    // space: xy = (Mul * uv + Add) * depth, for a perspective projection as
    // AdjustProjectionForShaderReconstruction returns it. The third column is the projection's
    // offset. It is zero for an ordinary view, and not for one tile of a large picture
    // (ScenePictureCapture), whose middle is not the camera's axis.
    struct ScreenToView
    {
        glm::vec2 Mul{ 1.0f };
        glm::vec2 Add{ 0.0f };
    };
    [[nodiscard]] inline ScreenToView ScreenToViewOf(const glm::mat4& reconstruction)
    {
        const glm::vec2 scale{ reconstruction[0][0], reconstruction[1][1] };
        const glm::vec2 offset{ reconstruction[2][0], reconstruction[2][1] };
        return { 2.0f / scale, (offset - 1.0f) / scale };
    }

    // The ROW-ORDER half of the same seam (#691, ADR 0011 amendment
    // (85)): every off-screen target is bottom-up on GL and top-down on
    // Vulkan, so this one predicate answers "does a top-left-origin consumer
    // have to flip?" for every reader — ImGui uv pairs, PNG row emission,
    // readback rect origins, entity-picking coordinates.
    //
    // It lives HERE, with the orientation convention it belongs to, rather
    // than in any one consumer: it was briefly duplicated as an inline
    // `GetAPI() == OpenGL` in three places, which is the same
    // enumerate-by-consumer drift amendment (59) is about (review finding).
    // ImGuiLayer::RenderTargetRowsAreBottomUp() is the uv-facing spelling and
    // forwards here; it is not a second source of truth.
    //
    // NOT for file-loaded textures: the stbi loader uploads those pre-flipped,
    // so they take the fixed GL-convention uv pair on both backends.
    [[nodiscard]] bool RenderTargetRowsAreBottomUp();
} // namespace OloEngine::RHI
