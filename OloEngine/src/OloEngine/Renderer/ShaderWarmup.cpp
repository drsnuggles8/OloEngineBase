#include "OloEnginePCH.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Renderer/ShaderWarmup.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Renderer/ShaderLibrary.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/GraphicsContext.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PipelineDrawDeclaration.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Core/Window.h"
#include "OloEngine/Async/Async.h"

#include <array>
#include <atomic>
#include <chrono>
#include <thread>

namespace OloEngine
{
    // ── Boot shader source (NDC fullscreen triangle + bitmap font) ───────
    // Draws a dark background with a centered progress bar, phase label,
    // and a "current / total" counter rendered with a 4×5 pixel font.

    static constexpr const char* s_BootVertexSrc = R"glsl(
#version 450 core
#ifdef OLO_VULKAN
// ADR 0011 §5 vertex pull: same 20-byte {vec3 position, vec2 uv} fullscreen
// triangle stream as the attribute branch, read by gl_VertexIndex through the
// engine-wide binding-57 pull block (the Vulkan pipeline has no vertex input
// state). OLO_VULKAN comes from the shaderc route only.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
layout(location = 0) out vec2 v_UV;

void main()
{
    int base = gl_VertexIndex * 5;
    vec2 pos = vec2(b_Vertices.v[base + 0], b_Vertices.v[base + 1]);
    // Vulkan NDC +Y points DOWN where GL's points up. This shader writes raw NDC
    // with no projection matrix, so it is the one shader that never passes through
    // the projection seam that owns the convention for everything else
    // (rhi-abstraction-boundary.md 13c) — the flip has to happen here. Without it
    // v_UV.y means "up" on GL and "down" on Vulkan, and BOTH consumers assume GL:
    // the layout (label 0.60 / counter 0.555 / bar 0.50, i.e. label above bar) and
    // the 4x5 glyph row index (py = 4 - lc.y*5). So the Vulkan boot screen rendered
    // the stack upside down AND every glyph vertically mirrored ('/' became '\').
    v_UV = vec2(pos.x, -pos.y) * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
#else
layout(location = 0) in vec3 a_Position;
layout(location = 0) out vec2 v_UV;

void main()
{
    v_UV = a_Position.xy * 0.5 + 0.5;
    gl_Position = vec4(a_Position.xy, 0.0, 1.0);
}
#endif
)glsl";

    static constexpr const char* s_BootFragmentSrc = R"glsl(
#version 450 core
layout(location = 0) in vec2 v_UV;
layout(location = 0) out vec4 o_Color;

layout(std140, binding = 26) uniform BootData
{
    float u_Progress;       // 0..1
    int   u_CurrentCount;   // current shader number
    int   u_TotalCount;     // total shader count
    int   u_Phase;          // 0=2D, 1=3D, 2=post-process, 3=linking
};

// ── 4x5 bitmap font ────────────────────────────────────────────────
// Each uint packs 5 rows of 4 pixels: row0 in bits [0:3] .. row4 in [16:19].
// Bit 0 of each nibble = leftmost pixel.
// Index: 0-9 = digits, 10-35 = A-Z, 36 = space, 37 = '/'
const uint FONT[38] = uint[38](
    0x69996u, 0x72232u, 0xF2496u, 0x78687u, 0x44F55u,  // 0-4
    0x7871Fu, 0x69716u, 0x2248Fu, 0x69696u, 0x68E96u,  // 5-9
    0x99F96u, 0x79797u, 0x61116u, 0x79997u, 0xF171Fu,  // A-E
    0x1171Fu, 0x69D16u, 0x99F99u, 0x72227u, 0x6544Cu,  // F-J
    0x95359u, 0xF1111u, 0x99FF9u, 0x9DFB9u, 0x69996u,  // K-O
    0x11797u, 0x86996u, 0x95797u, 0x68616u, 0x2222Fu,  // P-T
    0x69999u, 0x66999u, 0x9FF99u, 0x99699u, 0x22699u,  // U-Y
    0xF168Fu,                                            // Z
    0x00000u,                                            // space
    0x01248u                                             // '/'
);

bool fontPixel(int idx, int px, int py)
{
    if (idx < 0 || idx >= 38 || px < 0 || px >= 4 || py < 0 || py >= 5)
        return false;
    return (FONT[idx] & (1u << (uint(py) * 4u + uint(px)))) != 0u;
}

// ── Phase messages packed into one array ───────────────────────────
// 0: "2D SHADERS"  1: "3D SHADERS"  2: "POST PROCESS"  3: "LINKING"
const int MSG[52] = int[52](
    2,13,36,28,17,10,13,14,27,28,                       // offset  0, len 10
    3,13,36,28,17,10,13,14,27,28,                       // offset 10, len 10
    25,24,28,29,36,25,27,24,12,14,28,28,18,23,16,       // offset 20, len 15
    21,18,23,20,18,23,16,36,28,17,10,13,14,27,28,       // offset 35, len 15
    36,36                                                // padding
);

int msgOffset(int p) { return p <= 0 ? 0 : p == 1 ? 10 : p == 2 ? 20 : 35; }
int msgLen(int p)    { return p <= 1 ? 10 : 15; }

// Returns char index for counter digit at position `pos` in "curr / total"
int counterChar(int pos, int curr, int tot)
{
    int p = 0;
    if (curr >= 10) { if (pos == p) return curr / 10; p++; }
    if (pos == p) return curr % 10; p++;
    if (pos == p) return 36; p++;   // space
    if (pos == p) return 37; p++;   // '/'
    if (pos == p) return 36; p++;   // space
    if (tot >= 10) { if (pos == p) return tot / 10; p++; }
    if (pos == p) return tot % 10;
    return -1;
}
int counterLen(int curr, int tot)
{
    return (curr >= 10 ? 2 : 1) + 3 + (tot >= 10 ? 2 : 1);
}

void main()
{
    // Character cell size in UV  (tuned for ~1280x720)
    const float CW = 0.016;   // char pixel width
    const float CH = 0.036;   // char pixel height
    const float GAP = 0.004;  // inter-char gap
    const float CELL = CW + GAP;

    vec3 bg          = vec3(0.08);
    vec3 labelColor  = vec3(0.82);
    vec3 cntColor    = vec3(0.50, 0.65, 0.80);
    vec3 color       = bg;
    bool lit = false;

    // ── Phase label (centred above bar) ────────────────────────────
    int mLen  = msgLen(u_Phase);
    int mOff  = msgOffset(u_Phase);
    float mW  = float(mLen) * CELL;
    float mX  = 0.5 - mW * 0.5;
    float mY  = 0.60;

    int ci = int((v_UV.x - mX) / CELL);
    if (ci >= 0 && ci < mLen)
    {
        float ox = mX + float(ci) * CELL;
        vec2 lc  = (v_UV - vec2(ox, mY)) / vec2(CW, CH);
        if (lc.x >= 0.0 && lc.x < 1.0 && lc.y >= 0.0 && lc.y < 1.0)
        {
            int px = int(lc.x * 4.0);
            int py = 4 - int(lc.y * 5.0);
            if (fontPixel(MSG[mOff + ci], px, py)) { color = labelColor; lit = true; }
        }
    }

    // ── Counter  "curr / total" (centred, just above bar) ──────────
    if (!lit && u_TotalCount > 0)
    {
        int cLen = counterLen(u_CurrentCount, u_TotalCount);
        float cW = float(cLen) * CELL;
        float cX = 0.5 - cW * 0.5;
        float cY = 0.555;

        int ki = int((v_UV.x - cX) / CELL);
        if (ki >= 0 && ki < cLen)
        {
            int ch = counterChar(ki, u_CurrentCount, u_TotalCount);
            if (ch >= 0)
            {
                float ox2 = cX + float(ki) * CELL;
                vec2 lc2  = (v_UV - vec2(ox2, cY)) / vec2(CW, CH);
                if (lc2.x >= 0.0 && lc2.x < 1.0 && lc2.y >= 0.0 && lc2.y < 1.0)
                {
                    int px2 = int(lc2.x * 4.0);
                    int py2 = 4 - int(lc2.y * 5.0);
                    if (fontPixel(ch, px2, py2)) { color = cntColor; lit = true; }
                }
            }
        }
    }

    // ── Progress bar ───────────────────────────────────────────────
    if (!lit)
    {
        vec2 barMin = vec2(0.20, 0.47);
        vec2 barMax = vec2(0.80, 0.53);
        vec2 oMin   = barMin - vec2(0.003);
        vec2 oMax   = barMax + vec2(0.003);

        if (v_UV.x >= oMin.x && v_UV.x <= oMax.x &&
            v_UV.y >= oMin.y && v_UV.y <= oMax.y)
            color = vec3(0.25);

        if (v_UV.x >= barMin.x && v_UV.x <= barMax.x &&
            v_UV.y >= barMin.y && v_UV.y <= barMax.y)
        {
            color = vec3(0.12);
            float fillX = barMin.x + u_Progress * (barMax.x - barMin.x);
            if (v_UV.x <= fillX)
            {
                float t = (v_UV.x - barMin.x) / (barMax.x - barMin.x);
                color = mix(vec3(0.1, 0.6, 0.7), vec3(0.2, 0.4, 0.9), t);
            }
        }
    }

    o_Color = vec4(color, 1.0);
}
)glsl";

    // UBO data that matches the shader's std140 BootData block
    struct BootUBOData
    {
        f32 Progress;
        i32 CurrentCount;
        i32 TotalCount;
        i32 Phase;
    };

    static Ref<Shader> s_BootShader = nullptr;
    static Ref<UniformBuffer> s_BootUBO = nullptr;
    // What the progress frame draws, for the pipeline precache. Published at
    // Init and again with every progress frame: an unchanged set costs the
    // backend one lookup, and a pipeline session that started since (it
    // forgets what was published) is told again.
    static std::array<PipelineDrawDeclaration, 1> s_BootDraws;
    static u64 s_BootDrawsHash = 0;

    static void PublishBootDraw()
    {
        if (s_BootShader)
            RenderCommand::PublishDeclaredDraws(reinterpret_cast<u64>(&s_BootShader), s_BootDraws, s_BootDrawsHash);
    }

    void ShaderWarmup::Init()
    {
        OLO_PROFILE_FUNCTION();

        if (s_BootShader)
            return;

        s_BootShader = Shader::Create("__WarmupBoot", s_BootVertexSrc, s_BootFragmentSrc);
        s_BootUBO = UniformBuffer::Create(sizeof(BootUBOData), ShaderBindingLayout::UBO_BOOT);
        // The progress frame is drawn into the backbuffer before any frame
        // graph exists, so it declares its pipeline itself (#1669). It was the
        // one never-requested pipeline of a cold editor session.
        if (s_BootShader)
        {
            PipelineDrawDeclaration& draw = s_BootDraws[0];
            draw.Pass = "ShaderWarmup";
            draw.Program = s_BootShader;
            draw.Targets = DrawTargetSignature::ForBackbuffer();
            s_BootDrawsHash = HashDrawDeclarations(s_BootDraws);
            PublishBootDraw();
        }
        OLO_CORE_INFO("ShaderWarmup: Boot shader compiled");
    }

    namespace
    {
        // RenderProgressFrame shows progress in the window title. Put back the title
        // the window had before the warmup when it ends: the editor sets its own
        // ("<project> - <scene> - OloEditor") when a project opens, and warmup
        // can run after that, which left the title at "Loading ... (100%)".
        struct RestoreWindowTitle
        {
            explicit RestoreWindowTitle(Window* window)
                : m_Window(window), m_Title(window ? window->GetTitle() : std::string{})
            {
            }
            ~RestoreWindowTitle()
            {
                if (m_Window)
                    m_Window->SetTitle(m_Title);
            }
            RestoreWindowTitle(const RestoreWindowTitle&) = delete;
            RestoreWindowTitle& operator=(const RestoreWindowTitle&) = delete;

            Window* m_Window;
            std::string m_Title;
        };
    } // namespace

    void ShaderWarmup::RenderProgressFrame(const f32 progress, Window* window, const std::string_view label,
                                           const i32 current, const i32 total, const i32 phase)
    {
        OLO_PROFILE_FUNCTION();

        // Headless mode (tests, offline tooling): no window, no UI to draw.
        if (!window)
            return;

        LaunchProgressChannel::Report({ phase == 3 ? "Linking shaders" : "Preparing shaders",
                                        static_cast<u32>(current), static_cast<u32>(total) });
        if (!LaunchProgressChannel::BootFrameDue() || !s_BootShader || !s_BootShader->IsReady())
            return;
        PublishBootDraw();

        // While loading, the callback pumps with resize dispatch deferred.
        if (!LaunchProgressChannel::Active || !LaunchProgressChannel::Active->Present)
            window->PollEvents();
        window->SetTitle("OloEngine — Loading " + std::string(label) + " (" +
                         std::to_string(static_cast<int>(progress * 100.0f)) + "%)");

        const auto recordProgressDraws = [&](const u32 width, const u32 height)
        {
            auto fullscreenTriangle = MeshPrimitives::GetFullscreenTriangle();

            RenderCommand::BindDefaultFramebuffer();
            RenderCommand::SetViewport(0, 0, width, height);
            RenderCommand::SetClearColor({ 0.08f, 0.08f, 0.08f, 1.0f });
            RenderCommand::Clear();
            RenderCommand::SetDepthTest(false);
            RenderCommand::SetBlendState(false);

            s_BootShader->Bind();
            const BootUBOData uboData{ progress, current, total, phase };
            s_BootUBO->SetData(&uboData, sizeof(BootUBOData));

            fullscreenTriangle->Bind();
            RenderCommand::DrawIndexed(fullscreenTriangle);
            LaunchTimeline::Drawn(LaunchTimeline::Frame::Warmup);
        };

        // A backend whose SwapBuffers OWNS frame recording (Vulkan: acquire →
        // record → submit → present) drops facade draws issued outside the
        // bracket — the GL immediate-then-swap shape below presented only the
        // clear-fallback frame (a bare blue window for the whole warmup,
        // #691). Exchange the frame callback for one that records
        // this progress frame INSIDE the bracket, present, restore. During
        // startup the exchanged-out callback is simply null; a nested call
        // (RenderProgressFrame reached from inside a frame) is dropped by the
        // context's nested-present guard either way.
        if (auto* context = window->GetGraphicsContext(); context != nullptr && context->DrivesFrameRendering())
        {
            // Restore via RAII, not a straight-line call: the exchanged-in
            // callback captures this scope's locals by reference, so if the
            // present throws, a leaked callback dangles into the next frame.
            struct CallbackRestore
            {
                GraphicsContext* Context;
                GraphicsContext::FrameRenderCallback Previous;
                ~CallbackRestore()
                {
                    Context->SetFrameRenderCallback(std::move(Previous));
                }
            };
            const CallbackRestore restore{ context, context->ExchangeFrameRenderCallback(
                                                        [&](const GraphicsContext::FrameRenderTarget& target) -> bool
                                                        {
                                                            if (target.Width == 0 || target.Height == 0)
                                                                return false;
                                                            recordProgressDraws(target.Width, target.Height);
                                                            return true;
                                                        }) };
            window->SwapBuffers();
        }
        else
        {
            recordProgressDraws(window->GetWidth(), window->GetHeight());
            window->SwapBuffers();
        }
        LaunchProgressChannel::BootFramePresented();
    }

    TArray<Ref<Shader>> ShaderWarmup::LoadShadersParallel(
        ShaderLibrary& library, Window* window, const std::vector<std::string>& filepaths,
        const std::string_view label, const i32 phase)
    {
        OLO_PROFILE_FUNCTION();

        if (filepaths.empty())
        {
            return {};
        }

        // Headless mode, or the boot shader isn't ready yet: no progress UI
        // is possible either way — RenderProgressFrame is a total no-op
        // (no PollEvents, no SwapBuffers) whenever `!s_BootShader ||
        // !s_BootShader->IsReady()`, same guard RunWarmupScreen makes below.
        // Without this, the poll loop's RenderProgressFrame calls would do
        // nothing every iteration and it would busy-spin with no window pump
        // until the background PrepareParallel() task finishes — exactly the
        // unresponsive-window failure mode this function exists to avoid.
        if (!window || !s_BootShader || !s_BootShader->IsReady())
        {
            return library.LoadParallel(filepaths);
        }

        LaunchTimeline::Mark("shader_prepare_begin");
        std::atomic<u32> prepared{ 0 };
        const auto total = static_cast<i32>(filepaths.size());

        // Phase A (CPU compile) runs on a background task so THIS thread
        // stays free to pump window events and redraw the progress bar —
        // mirrors RunWarmupScreen's link-wait loop below, just for the CPU
        // half of the pipeline instead of the GPU-link half.
        TFuture<ShaderLibrary::PreparedShaderBatch> future = Async(
            EAsyncExecution::TaskGraph,
            [&library, &filepaths, &prepared]()
            {
                return library.PrepareParallel(filepaths, &prepared);
            });

        // TFuture has no waiting destructor. The lambda above captures
        // `library`/`filepaths`/`prepared` by reference from THIS stack
        // frame — if RenderProgressFrame ever throws before future.Get()
        // runs below, the background task must still be joined before this
        // function's locals are destroyed, or the task can go on touching
        // freed stack memory. This guard's destructor runs on every exit
        // path (normal or exceptional); Wait() on an already-completed
        // future (the normal path, after future.Get()) is a no-op.
        struct FutureJoinGuard
        {
            TFuture<ShaderLibrary::PreparedShaderBatch>* m_Future;
            ~FutureJoinGuard()
            {
                if (m_Future->IsValid())
                {
                    m_Future->Wait();
                }
            }
        } futureJoinGuard{ &future };

        // Poll at roughly one display frame. Without a throttle here the
        // loop is bounded only by SwapBuffers, so with vsync OFF it spins at
        // thousands of iterations per second — burning a CPU core the
        // TaskGraph compile workers need (eating into the very speedup this
        // function exists to deliver) and issuing one SetTitle (a
        // synchronous window-message call on Windows) per iteration for a
        // bar that changes at most `total` times.
        constexpr auto kPollInterval = FMonotonicTimeSpan::FromMilliseconds(16);
        const RestoreWindowTitle restoreTitle(window);
        while (!future.IsReady())
        {
            const auto current = static_cast<i32>(prepared.load());
            const f32 progress = total > 0 ? static_cast<f32>(current) / static_cast<f32>(total) : 1.0f;
            RenderProgressFrame(progress, window, label, current, total, phase);
            // A warm cache hit can finish while the first panel is swapping.
            // Wake on completion instead of charging another full frame.
            if (future.WaitFor(kPollInterval))
                break;
        }

        RenderProgressFrame(1.0f, window, label, total, total, phase);

        // Phase B — GL calls, must run on this (render) thread.
        LaunchTimeline::Mark("shader_finalize_begin");
        auto shaders = library.FinalizeParallel(future.Get());
        LaunchTimeline::Mark("shader_finalize_end");
        return shaders;
    }

    void ShaderWarmup::RunWarmupScreen(ShaderLibrary& library, Window* window)
    {
        OLO_PROFILE_FUNCTION();

        // Headless mode: no window means we can't render a progress UI.
        // Flush synchronously and return.
        if (!window)
        {
            library.FlushPendingShaders();
            return;
        }

        if (!s_BootShader || !s_BootShader->IsReady())
        {
            OLO_CORE_WARN("ShaderWarmup: Boot shader not available — flushing synchronously");
            library.FlushPendingShaders();
            return;
        }

        if (!library.HasPendingShaders())
        {
            OLO_CORE_INFO("ShaderWarmup: All shaders already ready — skipping warmup screen");
            return;
        }

        const u32 totalShaders = library.GetTotalCount();
        LaunchTimeline::Mark("shader_wait_begin");
        OLO_CORE_INFO("ShaderWarmup: Entering warmup loop ({} shaders pending)", library.GetPendingCount());
        const RestoreWindowTitle restoreTitle(window);

        while (library.HasPendingShaders())
        {
            if (!library.PollPendingShaders() && LaunchProgressChannel::Active)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));

            const u32 pending = library.GetPendingCount();
            const u32 ready = totalShaders - pending;
            const f32 progress = totalShaders > 0 ? static_cast<f32>(ready) / static_cast<f32>(totalShaders) : 1.0f;

            RenderProgressFrame(progress, window, "linking shaders", static_cast<i32>(ready), static_cast<i32>(totalShaders), 3);
        }

        LaunchTimeline::Mark("shader_wait_end");
        OLO_CORE_INFO("ShaderWarmup: All {} shaders ready", totalShaders);
    }

    void ShaderWarmup::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        // The declaration names the shader by pointer.
        RenderCommand::RetireDeclaredDraws(reinterpret_cast<u64>(&s_BootShader));
        s_BootDraws[0] = {};
        s_BootUBO.Reset();
        s_BootShader.Reset();
    }
} // namespace OloEngine
