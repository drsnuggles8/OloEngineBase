#pragma once

#include "OloEngine/Renderer/Camera/Camera.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/Camera/OrthographicCamera.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Renderer/Shader.h"

namespace OloEngine
{
    class Window;
    class RGBuilder;
    struct DrawTargetSignature;
    struct UIShape;

    class Renderer2D
    {
      public:
        // @param loadingWindow  Optional window used to draw the shader loading
        //                       progress bar. Pass nullptr for headless init.
        static void Init(Window* loadingWindow = nullptr);
        static void Shutdown();

        static void BeginScene(const Camera& camera, const glm::mat4& transform);
        static void BeginScene(const EditorCamera& camera);
        static void BeginScene(const OrthographicCamera& camera);
        static void EndScene();
        static void Flush();

        // Primitives
        static void DrawUIShape(glm::vec2 position, glm::vec2 size, const UIShape& shape, int entityID);
        static void DrawQuad(const glm::vec2& position, const glm::vec2& size, const glm::vec4& color);
        static void DrawQuad(const glm::vec3& position, const glm::vec2& size, const glm::vec4& color);
        static void DrawQuad(const glm::vec2& position, const glm::vec2& size, const Ref<Texture2D>& texture, f32 tilingFactor = 1.0f, const glm::vec4& tintColor = glm::vec4(1.0f));
        static void DrawQuad(const glm::vec3& position, const glm::vec2& size, const Ref<Texture2D>& texture, f32 tilingFactor = 1.0f, const glm::vec4& tintColor = glm::vec4(1.0f));
        static void DrawQuad(const glm::mat4& transform, const glm::vec4& color, int entityID = -1);
        static void DrawQuad(const glm::mat4& transform, const Ref<Texture2D>& texture, f32 tilingFactor = 1.0f, const glm::vec4& tintColor = glm::vec4(1.0f), int entityID = -1);
        // encodeSRGB: for a target that takes display-encoded colours (the UI's), encode the samples of an sRGB texture again.
        static void DrawQuad(const glm::mat4& transform, const Ref<Texture2D>& texture, const glm::vec2& uvMin, const glm::vec2& uvMax, const glm::vec4& tintColor = glm::vec4(1.0f), int entityID = -1, bool encodeSRGB = false);

        // Draw a quad with explicit corner positions and per-vertex colors (no transform matrix).
        // Vertices should be in counterclockwise order: bottom-left, bottom-right, top-right, top-left.
        static void DrawQuadVertices(const glm::vec3 positions[4], const glm::vec4 colors[4], int entityID = -1);
        static void DrawQuadVertices(const glm::vec3 positions[4], const glm::vec4 colors[4],
                                     const glm::vec2 texCoords[4], const Ref<Texture2D>& texture, int entityID = -1);

        static void DrawPolygon(const std::vector<glm::vec3>& vertices, const glm::vec4& color, int entityID);

        static void DrawRotatedQuad(const glm::vec2& position, const glm::vec2& size, f32 rotation, const glm::vec4& color);
        static void DrawRotatedQuad(const glm::vec3& position, const glm::vec2& size, f32 rotation, const glm::vec4& color);
        static void DrawRotatedQuad(const glm::vec2& position, const glm::vec2& size, f32 rotation, const Ref<Texture2D>& texture, f32 tilingFactor = 1.0f, const glm::vec4& tintColor = glm::vec4(1.0f));
        static void DrawRotatedQuad(const glm::vec3& position, const glm::vec2& size, f32 rotation, const Ref<Texture2D>& texture, f32 tilingFactor = 1.0f, const glm::vec4& tintColor = glm::vec4(1.0f));

        static void DrawCircle(const glm::mat4& transform, const glm::vec4& color, f32 thickness = 1.0f, f32 fade = 0.005f, int entityID = -1);

        static void DrawLine(const glm::vec3& p0, const glm::vec3& p1, const glm::vec4& color, int entityID = -1);

        static void DrawRect(const glm::vec3& position, const glm::vec2& size, const glm::vec4& color, int entityID = -1);
        static void DrawRect(const glm::mat4& transform, const glm::vec4& color, int entityID = -1);

        static void DrawSprite(const glm::mat4& transform, SpriteRendererComponent const& src, int entityID);

        struct TextParams
        {
            glm::vec4 Color{ 1.0f };
            f32 Kerning = 0.0f;
            f32 LineSpacing = 0.0f;
            f32 MaxWidth = 0.0f; // 0 = no wrapping
            // When true, the codepoint sequence is laid out right-to-left.
            // This is a visual-order reversal only — for pure RTL scripts
            // (Hebrew, Arabic word order) it produces correct results; full
            // Unicode BiDi for mixed-direction text and Arabic letter
            // joining are not implemented. Driven by the active locale's
            // TextDirection via LocalizationSystem.
            bool RightToLeft = false;
        };
        static void DrawString(const std::string& string, Ref<Font> font, const glm::mat4& transform, const TextParams& textParams, int entityID = -1);
        static void DrawString(const std::string& string, const glm::mat4& transform, const TextComponent& component, int entityID = -1);

        [[nodiscard("Store this!")]] static f32 GetLineWidth();
        static void SetLineWidth(f32 width);

        // Camera-relative rendering debug lever (issue #429). When false the
        // render origin is pinned to (0,0,0) so the 2D path reverts to exact
        // pre-#429 world-space behaviour. Default on. Mirrors
        // Renderer3D::SetCameraRelativeEnabled — used to A/B the feature
        // (before/after visual evidence) and to isolate a regression, not as
        // a user-facing setting.
        static void SetCameraRelativeEnabled(bool enabled);
        [[nodiscard("Store this!")]] static bool IsCameraRelativeEnabled();

        static ShaderLibrary& GetShaderLibrary();

        // The draw declarations of a 2D flush into `targets` (issue #1669):
        // the quad, polygon, circle, line and text programs. Called by the pass
        // whose target the 2D and UI batches are flushed into
        // (UICompositeRenderPass), which knows the target and its draw list;
        // this class owns the shaders.
        static void DeclareDraws(RGBuilder& builder, const DrawTargetSignature& targets);

        // The filepaths Init() loads into GetShaderLibrary() — exposed (issue
        // #908) so the headless ShaderPack bake enumerates EXACTLY what this
        // library will later try to serve from the pack. No GL call.
        [[nodiscard]] static std::vector<std::string> GetShaderFilepaths();

        // Stats
        struct Statistics
        {
            u32 DrawCalls = 0;
            u32 QuadCount = 0;

            [[nodiscard("Store this!")]] u32 GetTotalVertexCount() const
            {
                return QuadCount * 4;
            }
            [[nodiscard("Store this!")]] u32 GetTotalIndexCount() const
            {
                return QuadCount * 6;
            }
        };
        static void ResetStats();
        static Statistics GetStats();

        enum class FlushBatchKind : u8
        {
            Quad = 0,
            Polygon,
            Circle,
            Line,
            Text,
            Shape // SDF UI shapes (#2078); collected first so panels sit under their quads and labels
        };

        struct FlushTestConfig
        {
            Ref<Shader> QuadShader;
            Ref<Shader> PolygonShader;
            Ref<Shader> CircleShader;
            Ref<Shader> LineShader;
            Ref<Shader> TextShader;
            u32 QuadIndexCount = 0;
            u32 PolygonVertexCount = 0;
            u32 CircleIndexCount = 0;
            u32 LineVertexCount = 0;
            u32 TextIndexCount = 0;
            // Run OrderQuadAfterPendingText() instead of Flush(): the decision a UI quad makes.
            bool OrderQuadAfterText = false;
            // When set, receives the quad + text index counts still batched after the call, before
            // the state is restored: 0 shows OrderQuadAfterPendingText started a new batch.
            u32* PendingIndicesAfter = nullptr;
        };

        // CPU-only contract test seam: installs synthetic batch counts and caller-controlled
        // shader pointers, runs the real Renderer2D::Flush() collection/ordering/dispatch loop
        // with an observer instead of GPU draw calls, and restores all Renderer2D state on return.
        static void FlushForTesting(const FlushTestConfig& config, std::vector<FlushBatchKind>& outOrder);

        // A flush draws each primitive kind as one batch, quads before text. A UI quad that must
        // cover a label queued before it calls this first: queued text starts a new batch, so
        // submission order holds across text and quads (the UI's painter's order).
        static void OrderQuadAfterPendingText();

      private:
        static bool QuadMustFollowPendingText();
        static void StartBatch();
        static void NextBatch();

        // Shared BeginScene body: compute the grid-snapped render origin from
        // the camera world position, upload the view-projection made relative
        // to it, and start a fresh batch. See CameraRelative.h / issue #429.
        static void BeginSceneImpl(const glm::mat4& viewProjectionWorld, const glm::vec3& cameraWorldPos);

        // Push a line whose endpoints are ALREADY render-relative (origin
        // subtracted). The public DrawLine subtracts the origin first; the
        // transform-baked DrawRect(mat4) bakes relative and calls this
        // directly to avoid a double shift.
        static void DrawLineImpl(const glm::vec3& p0, const glm::vec3& p1, const glm::vec4& color, int entityID);

        static ShaderLibrary m_ShaderLibrary;
    };
} // namespace OloEngine
