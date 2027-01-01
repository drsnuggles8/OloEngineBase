#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Renderer2D.h"
#include "OloEngine/UI/UIShapes.h"
#include "OloEngine/UI/UIIconAtlas.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"

#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Core/UTF8.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/Buffer.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/SlugData.h"
#include "OloEngine/Renderer/ShaderWarmup.h"
#include "OloEngine/Core/Application.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <filesystem>
#include <utility>

namespace
{
    // The 2D shader filepaths Init() loads, and what Renderer2D::GetShaderFilepaths()
    // (issue #908) returns — ONE array, two readers, so the headless ShaderPack
    // bake can never enumerate a different set than what this library actually
    // tries to serve from the pack at runtime.
    constexpr std::array kShaderPaths2D = {
        "assets/shaders/Renderer2D_Quad.glsl",
        "assets/shaders/Renderer2D_UI.glsl",
        "assets/shaders/Renderer2D_Polygon.glsl",
        "assets/shaders/Renderer2D_Circle.glsl",
        "assets/shaders/Renderer2D_Line.glsl",
        "assets/shaders/Renderer2D_Text.glsl",
    };
} // namespace

namespace OloEngine
{
    struct QuadVertex
    {
        glm::vec3 Position;
        glm::vec4 Color;
        glm::vec2 TexCoord;
        f32 TexIndex;
        f32 TilingFactor;
        f32 EncodeSRGB; // 1: the texture's samples are linear light, the target takes display-encoded colours

        // Editor-only
        int EntityID;
    };

    struct PolygonVertex
    {
        glm::vec3 Position;
        glm::vec4 Color;

        // Editor-only
        int EntityID;
    };

    struct CircleVertex
    {
        glm::vec3 WorldPosition;
        glm::vec3 LocalPosition;
        glm::vec4 Color;
        f32 Thickness;
        f32 Fade;

        // Editor-only
        int EntityID;
    };

    struct LineVertex
    {
        glm::vec3 Position;
        glm::vec4 Color;

        // Editor-only
        int EntityID;
    };

    struct TextVertex
    {
        glm::vec3 Position;
        glm::vec4 Color;
        glm::vec2 TexCoord;      // em-space sample coordinates
        glm::vec4 BandTransform; // (scaleX, scaleY, offsetX, offsetY)
        glm::ivec4 GlyphData;    // (bandTexX, bandTexY, bandMaxX, bandMaxY)

        // Editor-only
        int EntityID;
    };

    struct Renderer2DData
    {
        static constexpr u32 MaxQuads = 20000;
        static constexpr u32 MaxVertices = MaxQuads * 4;
        static constexpr u32 MaxIndices = MaxQuads * 6;
        static constexpr u32 MaxTextureSlots = 32;

        Ref<VertexArray> QuadVertexArray;
        Ref<VertexBuffer> QuadVertexBuffer;
        Ref<Shader> QuadShader;
        Ref<Texture2D> WhiteTexture;
        Ref<VertexArray> UIVertexArray;
        Ref<Shader> UIShader;
        Ref<Texture2D> UIAtlas;
        UIShapeBatch Shapes;

        Ref<VertexArray> PolygonVertexArray;
        Ref<VertexBuffer> PolygonVertexBuffer;
        Ref<Shader> PolygonShader;

        Ref<VertexArray> CircleVertexArray;
        Ref<VertexBuffer> CircleVertexBuffer;
        Ref<Shader> CircleShader;

        Ref<VertexArray> LineVertexArray;
        Ref<VertexBuffer> LineVertexBuffer;
        Ref<Shader> LineShader;

        Ref<VertexArray> TextVertexArray;
        Ref<VertexBuffer> TextVertexBuffer;
        Ref<Shader> TextShader;

        u32 QuadIndexCount = 0;
        QuadVertex* QuadVertexBufferBase = nullptr;
        QuadVertex* QuadVertexBufferPtr = nullptr;

        u32 PolygonVertexCount = 0;
        PolygonVertex* PolygonVertexBufferBase = nullptr;
        PolygonVertex* PolygonVertexBufferPtr = nullptr;

        u32 CircleIndexCount = 0;
        CircleVertex* CircleVertexBufferBase = nullptr;
        CircleVertex* CircleVertexBufferPtr = nullptr;

        u32 LineVertexCount = 0;
        LineVertex* LineVertexBufferBase = nullptr;
        LineVertex* LineVertexBufferPtr = nullptr;

        u32 TextIndexCount = 0;
        TextVertex* TextVertexBufferBase = nullptr;
        TextVertex* TextVertexBufferPtr = nullptr;

        f32 LineWidth = 2.0f;

        std::array<Ref<Texture2D>, MaxTextureSlots> TextureSlots;
        // 0 = white texture
        u32 TextureSlotIndex = 1;

        Ref<Texture2D> SlugCurveTexture;
        Ref<Texture2D> SlugBandTexture;

        glm::vec4 QuadVertexPositions[4]{};

        // Camera-relative rendering (issue #429). RenderOrigin is the camera
        // position snapped to a coarse grid; every world vertex is baked
        // relative to it and the uploaded view-projection is made relative to
        // the same origin, so the CPU bake and the GPU projection both work
        // near 0 where f32 is precise. (0,0,0) near the world origin — a
        // byte-identical no-op there. CameraRelativeEnabled is the debug lever
        // that pins the origin to (0,0,0).
        glm::vec3 RenderOrigin = glm::vec3(0.0f);
        bool CameraRelativeEnabled = true;

        Renderer2D::Statistics Stats;

        struct CameraData
        {
            glm::mat4 ViewProjection;
        };
        CameraData CameraBuffer{};
        Ref<UniformBuffer> CameraUniformBuffer;
    };

    static Renderer2DData s_Data;

    ShaderLibrary Renderer2D::m_ShaderLibrary;

    std::vector<std::string> Renderer2D::GetShaderFilepaths()
    {
        return std::vector<std::string>(kShaderPaths2D.begin(), kShaderPaths2D.end());
    }

    void Renderer2D::Init(Window* loadingWindow)
    {
        OLO_PROFILE_FUNCTION();

        // A CI-baked pack (issue #908) is optional — LoadShaderPack() is a
        // no-op when the file doesn't exist, so Load() below falls back to
        // compiling from source, same as it always has.
        m_ShaderLibrary.LoadShaderPack("assets/ShaderPack.osp");

        Window* window = loadingWindow;

        s_Data.QuadVertexArray = VertexArray::Create();

        s_Data.QuadVertexBuffer = VertexBuffer::Create(OloEngine::Renderer2DData::MaxVertices * sizeof(QuadVertex));
        s_Data.QuadVertexBuffer->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                                             { ShaderDataType::Float4, "a_Color" },
                                             { ShaderDataType::Float2, "a_TexCoord" },
                                             { ShaderDataType::Float, "a_TexIndex" },
                                             { ShaderDataType::Float, "a_TilingFactor" },
                                             { ShaderDataType::Float, "a_EncodeSRGB" },
                                             { ShaderDataType::Int, "a_EntityID" } });
        s_Data.QuadVertexArray->AddVertexBuffer(s_Data.QuadVertexBuffer);

        s_Data.QuadVertexBufferBase = new QuadVertex[OloEngine::Renderer2DData::MaxVertices];

        auto* quadIndices = new u32[OloEngine::Renderer2DData::MaxIndices];

        u32 offset = 0;
        for (u32 i = 0; i < OloEngine::Renderer2DData::MaxIndices; i += 6)
        {
            quadIndices[i + 0] = offset + 0;
            quadIndices[i + 1] = offset + 1;
            quadIndices[i + 2] = offset + 2;

            quadIndices[i + 3] = offset + 2;
            quadIndices[i + 4] = offset + 3;
            quadIndices[i + 5] = offset + 0;

            offset += 4;
        }

        Ref<IndexBuffer> const quadIB = IndexBuffer::Create(quadIndices, OloEngine::Renderer2DData::MaxIndices);
        s_Data.QuadVertexArray->SetIndexBuffer(quadIB);

        s_Data.UIVertexArray = VertexArray::Create();
        auto uiBuffer = VertexBuffer::Create(UIShapeBatch::Capacity * 4 * sizeof(UIShapeVertex));
        uiBuffer->SetLayout({ { ShaderDataType::Float4, "a_PositionLocal" },
                              { ShaderDataType::Float4, "a_SizeWidthDash" },
                              { ShaderDataType::Float4, "a_Radii" },
                              { ShaderDataType::Float4, "a_Fill" },
                              { ShaderDataType::Float4, "a_End" },
                              { ShaderDataType::Float4, "a_Border" },
                              { ShaderDataType::Float4, "a_Shadow" },
                              { ShaderDataType::Float4, "a_OffsetBlurIcon" },
                              { ShaderDataType::Float4, "a_Outline" },
                              { ShaderDataType::Float4, "a_Material" },
                              { ShaderDataType::Float4, "a_LineDepth" },
                              { ShaderDataType::Float4, "a_Line" },
                              { ShaderDataType::Int, "a_EntityID" } });
        s_Data.UIVertexArray->AddVertexBuffer(uiBuffer);
        s_Data.UIVertexArray->SetIndexBuffer(quadIB);
        TextureSpecification spec;
        spec.Width = spec.Height = UIIconAtlas::Width;
        spec.GenerateMips = false;
        s_Data.UIAtlas = Texture2D::Create(spec);
        auto pixels = UIIconAtlas::Rasterize();
        s_Data.UIAtlas->SetData(pixels.GetData(), static_cast<u32>(pixels.Num()) * sizeof(u32));
        delete[] quadIndices;

        // Polygons
        s_Data.PolygonVertexArray = VertexArray::Create();

        s_Data.PolygonVertexBuffer = VertexBuffer::Create(OloEngine::Renderer2DData::MaxVertices * sizeof(PolygonVertex));
        s_Data.PolygonVertexBuffer->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                                                { ShaderDataType::Float4, "a_Color" },
                                                { ShaderDataType::Int, "a_EntityID" } });
        s_Data.PolygonVertexArray->AddVertexBuffer(s_Data.PolygonVertexBuffer);
        s_Data.PolygonVertexBufferBase = new PolygonVertex[OloEngine::Renderer2DData::MaxVertices];

        // Circles
        s_Data.CircleVertexArray = VertexArray::Create();

        s_Data.CircleVertexBuffer = VertexBuffer::Create(OloEngine::Renderer2DData::MaxVertices * sizeof(CircleVertex));
        s_Data.CircleVertexBuffer->SetLayout({ { ShaderDataType::Float3, "a_WorldPosition" },
                                               { ShaderDataType::Float3, "a_LocalPosition" },
                                               { ShaderDataType::Float4, "a_Color" },
                                               { ShaderDataType::Float, "a_Thickness" },
                                               { ShaderDataType::Float, "a_Fade" },
                                               { ShaderDataType::Int, "a_EntityID" } });
        s_Data.CircleVertexArray->AddVertexBuffer(s_Data.CircleVertexBuffer);
        s_Data.CircleVertexArray->SetIndexBuffer(quadIB); // Use quad IB
        s_Data.CircleVertexBufferBase = new CircleVertex[Renderer2DData::MaxVertices];

        // Lines
        s_Data.LineVertexArray = VertexArray::Create();

        s_Data.LineVertexBuffer = VertexBuffer::Create(Renderer2DData::MaxVertices * sizeof(LineVertex));
        s_Data.LineVertexBuffer->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                                             { ShaderDataType::Float4, "a_Color" },
                                             { ShaderDataType::Int, "a_EntityID" } });
        s_Data.LineVertexArray->AddVertexBuffer(s_Data.LineVertexBuffer);
        s_Data.LineVertexBufferBase = new LineVertex[Renderer2DData::MaxVertices];

        // Text
        s_Data.TextVertexArray = VertexArray::Create();

        s_Data.TextVertexBuffer = VertexBuffer::Create(Renderer2DData::MaxVertices * sizeof(TextVertex));
        s_Data.TextVertexBuffer->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                                             { ShaderDataType::Float4, "a_Color" },
                                             { ShaderDataType::Float2, "a_TexCoord" },
                                             { ShaderDataType::Float4, "a_BandTransform" },
                                             { ShaderDataType::Int4, "a_GlyphData" },
                                             { ShaderDataType::Int, "a_EntityID" } });
        s_Data.TextVertexArray->AddVertexBuffer(s_Data.TextVertexBuffer);
        s_Data.TextVertexArray->SetIndexBuffer(quadIB);
        s_Data.TextVertexBufferBase = new TextVertex[Renderer2DData::MaxVertices];

        s_Data.WhiteTexture = Texture2D::Create(TextureSpecification());
        u32 whiteTextureData = 0xffffffffU;
        s_Data.WhiteTexture->SetData(&whiteTextureData, sizeof(u32));

        i32 samplers[OloEngine::Renderer2DData::MaxTextureSlots]{};
        for (u32 i = 0; i < OloEngine::Renderer2DData::MaxTextureSlots; ++i)
        {
            samplers[i] = i;
        }

        // CPU-side compile of independent shaders runs in parallel across
        // shaders (issue #907) — GL program creation/link still happens
        // sequentially afterward on this (render) thread; see
        // ShaderWarmup::LoadShadersParallel.
        OLO_CORE_INFO("Renderer2D::Init: Loading 2D shaders...");
        const std::vector<std::string> shaderPaths2D(kShaderPaths2D.begin(), kShaderPaths2D.end());
        ShaderWarmup::LoadShadersParallel(m_ShaderLibrary, window, shaderPaths2D, "2D shaders", 0);
        OLO_CORE_INFO("Renderer2D::Init: 2D shaders loaded");

        // Wait for any remaining async GPU links before resolving shader refs.
        ShaderWarmup::RunWarmupScreen(m_ShaderLibrary, window);

        s_Data.UIShader = m_ShaderLibrary.Get("Renderer2D_UI");
        s_Data.QuadShader = m_ShaderLibrary.Get("Renderer2D_Quad");
        s_Data.PolygonShader = m_ShaderLibrary.Get("Renderer2D_Polygon");
        s_Data.CircleShader = m_ShaderLibrary.Get("Renderer2D_Circle");
        s_Data.LineShader = m_ShaderLibrary.Get("Renderer2D_Line");
        s_Data.TextShader = m_ShaderLibrary.Get("Renderer2D_Text");

        // Set first texture slot to 0
        s_Data.TextureSlots[0] = s_Data.WhiteTexture;

        s_Data.QuadVertexPositions[0] = { -0.5f, -0.5f, 0.0f, 1.0f };
        s_Data.QuadVertexPositions[1] = { 0.5f, -0.5f, 0.0f, 1.0f };
        s_Data.QuadVertexPositions[2] = { 0.5f, 0.5f, 0.0f, 1.0f };
        s_Data.QuadVertexPositions[3] = { -0.5f, 0.5f, 0.0f, 1.0f };

        s_Data.CameraUniformBuffer = UniformBuffer::Create(sizeof(Renderer2DData::CameraData), 0, "CameraMatrices", "Camera");
    }

    void Renderer2D::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        delete[] s_Data.QuadVertexBufferBase;
        s_Data.QuadVertexBufferBase = nullptr;
        delete[] s_Data.PolygonVertexBufferBase;
        s_Data.PolygonVertexBufferBase = nullptr;
        delete[] s_Data.CircleVertexBufferBase;
        s_Data.CircleVertexBufferBase = nullptr;
        delete[] s_Data.LineVertexBufferBase;
        s_Data.LineVertexBufferBase = nullptr;
        delete[] s_Data.TextVertexBufferBase;
        s_Data.TextVertexBufferBase = nullptr;

        // Release the GPU-object Refs too: s_Data is static, so without this
        // they survive to static destruction — AFTER the window destroyed the
        // graphics context. GL never noticed; on Vulkan every one of these is
        // a VMA allocation still alive at vmaDestroyAllocator, which aborts
        // with "allocations not freed" on window close (#691).
        s_Data.QuadVertexArray.Reset();
        s_Data.QuadVertexBuffer.Reset();
        s_Data.QuadShader.Reset();
        s_Data.UIShader.Reset();
        s_Data.UIVertexArray.Reset();
        s_Data.UIAtlas.Reset();
        s_Data.Shapes.Reset();
        s_Data.WhiteTexture.Reset();
        s_Data.PolygonVertexArray.Reset();
        s_Data.PolygonVertexBuffer.Reset();
        s_Data.PolygonShader.Reset();
        s_Data.CircleVertexArray.Reset();
        s_Data.CircleVertexBuffer.Reset();
        s_Data.CircleShader.Reset();
        s_Data.LineVertexArray.Reset();
        s_Data.LineVertexBuffer.Reset();
        s_Data.LineShader.Reset();
        s_Data.TextVertexArray.Reset();
        s_Data.TextVertexBuffer.Reset();
        s_Data.TextShader.Reset();
        s_Data.SlugCurveTexture.Reset();
        s_Data.SlugBandTexture.Reset();
        // The camera UBO too: no VMA allocation behind it on Vulkan (frame-
        // arena backed), but its destructor unregisters from the binding-state
        // and root-object singletons — at static-destruction time those may
        // already be gone (review finding, #691).
        s_Data.CameraUniformBuffer.Reset();
        for (auto& slot : s_Data.TextureSlots)
        {
            slot.Reset();
        }
        // The 2D shader library is its own static (separate from
        // Renderer3D's) — same must-not-outlive-the-context rule.
        m_ShaderLibrary.Clear();
    }

    void Renderer2D::BeginSceneImpl(const glm::mat4& viewProjectionWorld, const glm::vec3& cameraWorldPos)
    {
        // Camera-relative rendering (issue #429): pick a grid-snapped render
        // origin near the camera and render everything relative to it, so both
        // the CPU vertex bake (transform * local, done in DrawQuad/Circle/...)
        // and the GPU projection work near 0 where f32 has abundant precision.
        // Near the world origin — or with the debug lever off — the origin is
        // exactly (0,0,0) and MakeViewProjectionRelative is a byte-identical
        // no-op. Unlike the 3D pattern-shader sites this needs NO shader change:
        // VP_rel * (worldPos - O) == VP_world * worldPos, so the 2D shaders
        // that only project a_Position / a_WorldPosition stay correct unmodified.
        s_Data.RenderOrigin = s_Data.CameraRelativeEnabled ? ComputeRenderOrigin(cameraWorldPos) : glm::vec3(0.0f);
        // AdjustProjectionForBackend: the 2D camera UBO feeds gl_Position
        // directly, so it needs the same Vulkan clip-space adjustment the 3D
        // camera packing applies (RenderPipeline / CommandDispatch) — without
        // it every Renderer2D scene rendered vertically mirrored under
        // Vulkan (#691, found by the 80-scene A/B sweep's
        // LuaGameplayTest). Identity on GL.
        s_Data.CameraBuffer.ViewProjection =
            RHI::AdjustProjectionForBackend(MakeViewProjectionRelative(viewProjectionWorld, s_Data.RenderOrigin));

        UniformData data = { &s_Data.CameraBuffer, sizeof(Renderer2DData::CameraData), 0 };
        s_Data.CameraUniformBuffer->SetData(data);
        // Re-bind to ensure this UBO is active at binding point 0.
        // Renderer3D binds its own camera UBO to the same slot, overwriting the binding.
        s_Data.CameraUniformBuffer->Bind();

        StartBatch();
    }

    void Renderer2D::BeginScene(const OrthographicCamera& camera)
    {
        OLO_PROFILE_FUNCTION();

        BeginSceneImpl(camera.GetViewProjectionMatrix(), camera.GetPosition());
    }

    void Renderer2D::BeginScene(const Camera& camera, const glm::mat4& transform)
    {
        OLO_PROFILE_FUNCTION();

        // The camera world position is the translation column of its world
        // transform (the render origin needs the camera's world location, not
        // the inverse-transform view maths).
        BeginSceneImpl(camera.GetProjection() * glm::inverse(transform), glm::vec3(transform[3]));
    }

    void Renderer2D::BeginScene(const EditorCamera& camera)
    {
        OLO_PROFILE_FUNCTION();

        BeginSceneImpl(camera.GetViewProjection(), camera.GetPosition());
    }

    void Renderer2D::EndScene()
    {
        OLO_PROFILE_FUNCTION();

        Flush();
    }

    void Renderer2D::StartBatch()
    {
        s_Data.Shapes.Clear();
        s_Data.QuadIndexCount = 0;
        s_Data.QuadVertexBufferPtr = s_Data.QuadVertexBufferBase;

        s_Data.PolygonVertexCount = 0;
        s_Data.PolygonVertexBufferPtr = s_Data.PolygonVertexBufferBase;

        s_Data.CircleIndexCount = 0;
        s_Data.CircleVertexBufferPtr = s_Data.CircleVertexBufferBase;

        s_Data.LineVertexCount = 0;
        s_Data.LineVertexBufferPtr = s_Data.LineVertexBufferBase;

        s_Data.TextIndexCount = 0;
        s_Data.TextVertexBufferPtr = s_Data.TextVertexBufferBase;

        s_Data.TextureSlotIndex = 1;
    }

    void Renderer2D::DeclareDraws(RGBuilder& builder, const DrawTargetSignature& targets)
    {
        // Which batches a frame flushes is decided by what the scene and the
        // UI draw, which no declaration input describes: all are declared.
        builder.DeclareDraw(targets, s_Data.QuadShader);
        builder.DeclareDraw(targets, s_Data.UIShader);
        builder.DeclareDraw(targets, s_Data.PolygonShader);
        builder.DeclareDraw(targets, s_Data.CircleShader);
        builder.DeclareDraw(targets, s_Data.LineShader);
        builder.DeclareDraw(targets, s_Data.TextShader);
    }

    namespace
    {
        using FlushObserverFn = void (*)(Renderer2D::FlushBatchKind, void*);
        FlushObserverFn s_FlushObserver = nullptr;
        void* s_FlushObserverUserData = nullptr;
    } // namespace

    void Renderer2D::FlushForTesting(const FlushTestConfig& config, std::vector<FlushBatchKind>& outOrder)
    {
        outOrder.clear();

        struct RestoreState
        {
            Ref<Shader> QuadShader = s_Data.QuadShader;
            Ref<Shader> PolygonShader = s_Data.PolygonShader;
            Ref<Shader> CircleShader = s_Data.CircleShader;
            Ref<Shader> LineShader = s_Data.LineShader;
            Ref<Shader> TextShader = s_Data.TextShader;
            u32 QuadIndexCount = s_Data.QuadIndexCount;
            u32 PolygonVertexCount = s_Data.PolygonVertexCount;
            u32 CircleIndexCount = s_Data.CircleIndexCount;
            u32 LineVertexCount = s_Data.LineVertexCount;
            u32 TextIndexCount = s_Data.TextIndexCount;
            u32 TextureSlotIndex = s_Data.TextureSlotIndex;
            // StartBatch (run by OrderQuadAfterPendingText's NextBatch) rewinds every write pointer.
            decltype(s_Data.QuadVertexBufferPtr) QuadVertexBufferPtr = s_Data.QuadVertexBufferPtr;
            decltype(s_Data.PolygonVertexBufferPtr) PolygonVertexBufferPtr = s_Data.PolygonVertexBufferPtr;
            decltype(s_Data.CircleVertexBufferPtr) CircleVertexBufferPtr = s_Data.CircleVertexBufferPtr;
            decltype(s_Data.LineVertexBufferPtr) LineVertexBufferPtr = s_Data.LineVertexBufferPtr;
            decltype(s_Data.TextVertexBufferPtr) TextVertexBufferPtr = s_Data.TextVertexBufferPtr;
            Ref<Texture2D> SlugCurveTexture = s_Data.SlugCurveTexture;
            Ref<Texture2D> SlugBandTexture = s_Data.SlugBandTexture;
            Statistics Stats = s_Data.Stats;
            // A live UI shape batch is set aside, so the synthetic flush sees only the config's batches.
            UIShapeBatch Shapes = std::move(s_Data.Shapes);
            FlushObserverFn Observer = s_FlushObserver;
            void* ObserverUserData = s_FlushObserverUserData;

            ~RestoreState()
            {
                s_Data.QuadShader = std::move(QuadShader);
                s_Data.PolygonShader = std::move(PolygonShader);
                s_Data.CircleShader = std::move(CircleShader);
                s_Data.LineShader = std::move(LineShader);
                s_Data.TextShader = std::move(TextShader);
                s_Data.QuadIndexCount = QuadIndexCount;
                s_Data.PolygonVertexCount = PolygonVertexCount;
                s_Data.CircleIndexCount = CircleIndexCount;
                s_Data.LineVertexCount = LineVertexCount;
                s_Data.TextIndexCount = TextIndexCount;
                s_Data.TextureSlotIndex = TextureSlotIndex;
                s_Data.QuadVertexBufferPtr = QuadVertexBufferPtr;
                s_Data.PolygonVertexBufferPtr = PolygonVertexBufferPtr;
                s_Data.CircleVertexBufferPtr = CircleVertexBufferPtr;
                s_Data.LineVertexBufferPtr = LineVertexBufferPtr;
                s_Data.TextVertexBufferPtr = TextVertexBufferPtr;
                s_Data.SlugCurveTexture = std::move(SlugCurveTexture);
                s_Data.SlugBandTexture = std::move(SlugBandTexture);
                s_Data.Stats = Stats;
                s_Data.Shapes = std::move(Shapes);
                s_FlushObserver = Observer;
                s_FlushObserverUserData = ObserverUserData;
            }
        } restore;
        s_Data.Shapes.Clear();

        s_Data.QuadShader = config.QuadShader;
        s_Data.PolygonShader = config.PolygonShader;
        s_Data.CircleShader = config.CircleShader;
        s_Data.LineShader = config.LineShader;
        s_Data.TextShader = config.TextShader;
        s_Data.QuadIndexCount = config.QuadIndexCount;
        s_Data.PolygonVertexCount = config.PolygonVertexCount;
        s_Data.CircleIndexCount = config.CircleIndexCount;
        s_Data.LineVertexCount = config.LineVertexCount;
        s_Data.TextIndexCount = config.TextIndexCount;
        s_Data.TextureSlotIndex = 0;
        s_Data.SlugCurveTexture.Reset();
        s_Data.SlugBandTexture.Reset();

        s_FlushObserver = [](FlushBatchKind kind, void* userData)
        {
            static_cast<std::vector<FlushBatchKind>*>(userData)->push_back(kind);
        };
        s_FlushObserverUserData = &outOrder;

        // The quad-after-text mode runs the production helper itself, so the test fails if it
        // stops starting a new batch; RestoreState undoes everything its StartBatch resets.
        if (config.OrderQuadAfterText)
        {
            OrderQuadAfterPendingText();
        }
        else
        {
            Flush();
        }
        if (config.PendingIndicesAfter != nullptr)
        {
            *config.PendingIndicesAfter = s_Data.QuadIndexCount + s_Data.TextIndexCount;
        }
    }

    bool Renderer2D::QuadMustFollowPendingText()
    {
        return s_Data.TextIndexCount > 0;
    }

    void Renderer2D::OrderQuadAfterPendingText()
    {
        if (QuadMustFollowPendingText())
        {
            NextBatch();
        }
    }

    void Renderer2D::Flush()
    {
        struct DrawCall
        {
            FlushBatchKind Kind = FlushBatchKind::Quad;
            Ref<Shader> Shader;
            std::vector<Ref<Texture2D>> Textures;
            u32 IndexCount = 0;
            void* VertexBufferBase = nullptr;
            u32 VertexBufferSize = 0;
            Ref<VertexArray> VertexArray;
        };

        auto byteSpan = [](const void* base, const void* ptr) -> u32
        {
            if (base == nullptr || ptr == nullptr)
                return 0;
            return static_cast<u32>(std::bit_cast<const std::byte*>(ptr) - std::bit_cast<const std::byte*>(base));
        };

        std::vector<DrawCall> drawCalls;

        if (const u32 count = s_Data.Shapes.Count(); count > 0)
        {
            DrawCall call;
            call.Kind = FlushBatchKind::Shape;
            call.Shader = s_Data.UIShader;
            call.Textures.push_back(s_Data.UIAtlas);
            call.Textures.push_back(s_Data.Shapes.Material() ? s_Data.Shapes.Material() : s_Data.WhiteTexture);
            call.IndexCount = count * 6;
            call.VertexBufferBase = s_Data.Shapes.Data();
            call.VertexBufferSize = count * 4 * sizeof(UIShapeVertex);
            call.VertexArray = s_Data.UIVertexArray;
            drawCalls.push_back(call);
        }

        // Collect draw calls for quads
        if (s_Data.QuadIndexCount)
        {
            DrawCall drawCall;
            drawCall.Kind = FlushBatchKind::Quad;
            drawCall.Shader = s_Data.QuadShader;
            drawCall.Textures.assign(s_Data.TextureSlots.begin(), s_Data.TextureSlots.begin() + s_Data.TextureSlotIndex);
            drawCall.IndexCount = s_Data.QuadIndexCount;
            drawCall.VertexBufferBase = s_Data.QuadVertexBufferBase;
            drawCall.VertexBufferSize = byteSpan(s_Data.QuadVertexBufferBase, s_Data.QuadVertexBufferPtr);
            drawCall.VertexArray = s_Data.QuadVertexArray;
            drawCalls.push_back(drawCall);
        }

        // Collect draw calls for polygons
        if (s_Data.PolygonVertexCount)
        {
            DrawCall drawCall;
            drawCall.Kind = FlushBatchKind::Polygon;
            drawCall.Shader = s_Data.PolygonShader;
            drawCall.IndexCount = s_Data.PolygonVertexCount;
            drawCall.VertexBufferBase = s_Data.PolygonVertexBufferBase;
            drawCall.VertexBufferSize = byteSpan(s_Data.PolygonVertexBufferBase, s_Data.PolygonVertexBufferPtr);
            drawCall.VertexArray = s_Data.PolygonVertexArray;
            drawCalls.push_back(drawCall);
        }

        // Collect draw calls for circles
        if (s_Data.CircleIndexCount)
        {
            DrawCall drawCall;
            drawCall.Kind = FlushBatchKind::Circle;
            drawCall.Shader = s_Data.CircleShader;
            drawCall.IndexCount = s_Data.CircleIndexCount;
            drawCall.VertexBufferBase = s_Data.CircleVertexBufferBase;
            drawCall.VertexBufferSize = byteSpan(s_Data.CircleVertexBufferBase, s_Data.CircleVertexBufferPtr);
            drawCall.VertexArray = s_Data.CircleVertexArray;
            drawCalls.push_back(drawCall);
        }

        // Collect draw calls for lines
        if (s_Data.LineVertexCount)
        {
            DrawCall drawCall;
            drawCall.Kind = FlushBatchKind::Line;
            drawCall.Shader = s_Data.LineShader;
            drawCall.IndexCount = s_Data.LineVertexCount;
            drawCall.VertexBufferBase = s_Data.LineVertexBufferBase;
            drawCall.VertexBufferSize = byteSpan(s_Data.LineVertexBufferBase, s_Data.LineVertexBufferPtr);
            drawCall.VertexArray = s_Data.LineVertexArray;
            drawCalls.push_back(drawCall);
        }

        // Collect draw calls for text
        if (s_Data.TextIndexCount)
        {
            DrawCall drawCall;
            drawCall.Kind = FlushBatchKind::Text;
            drawCall.Shader = s_Data.TextShader;
            if (s_Data.SlugCurveTexture)
            {
                drawCall.Textures.push_back(s_Data.SlugCurveTexture);
            }
            if (s_Data.SlugBandTexture)
            {
                drawCall.Textures.push_back(s_Data.SlugBandTexture);
            }
            drawCall.IndexCount = s_Data.TextIndexCount;
            drawCall.VertexBufferBase = s_Data.TextVertexBufferBase;
            drawCall.VertexBufferSize = byteSpan(s_Data.TextVertexBufferBase, s_Data.TextVertexBufferPtr);
            drawCall.VertexArray = s_Data.TextVertexArray;
            drawCalls.push_back(drawCall);
        }

        // Preserve deterministic painter's order (UI shapes -> quads -> polygons -> circles -> lines
        // -> text). Each primitive kind has its own distinct shader, so sorting by Ref<Shader> pointer
        // address performed no batching while non-deterministically drawing text behind quads
        // whenever TextShader allocated at a lower address than QuadShader.

        // Execute draw calls
        for (const auto& drawCall : drawCalls)
        {
            if (s_FlushObserver != nullptr)
            {
                s_FlushObserver(drawCall.Kind, s_FlushObserverUserData);
                ++s_Data.Stats.DrawCalls;
                continue;
            }

            drawCall.VertexArray->Bind();
            drawCall.Shader->Bind();

            // Bind textures. THROUGH THE SEAM, so a converted 2D shader can read
            // offsets from the shared table — the shader above is already bound, so
            // the fork on IsBoundProgramBindless() is answerable, and a slot-based
            // draw (Renderer2D_Quad, which keeps its 32-sampler array) takes the
            // fallback and gets its real bind (issue #691).
            //
            // Persistent: these are font atlases and asset textures that outlive
            // the frame, so their descriptors are memoised rather than ringed.
            for (u32 i = 0; i < drawCall.Textures.size(); ++i)
            {
                HeapBinding::BindTextureOrOffset(i, drawCall.Textures[i]->GetRHIHandle(),
                                                 RHI::HeapSlotLifetime::Persistent);
            }
            HeapBinding::FlushOffsets();

            // The draw below indexes only what its batch wrote.
            const VertexData data{ .data = drawCall.VertexBufferBase, .size = drawCall.VertexBufferSize, .replacesContent = true };
            for (auto vertexBuffer : drawCall.VertexArray->GetVertexBuffers())
            {
                vertexBuffer->SetData(data);
            }

            if (drawCall.VertexArray == s_Data.UIVertexArray || drawCall.VertexArray == s_Data.QuadVertexArray || drawCall.VertexArray == s_Data.CircleVertexArray || drawCall.VertexArray == s_Data.TextVertexArray)
            {
                RenderCommand::DrawIndexed(drawCall.VertexArray, drawCall.IndexCount);
            }
            else if (drawCall.VertexArray == s_Data.PolygonVertexArray)
            {
                RenderCommand::DrawArrays(drawCall.VertexArray, drawCall.IndexCount);
            }
            else if (drawCall.VertexArray == s_Data.LineVertexArray)
            {
                RenderCommand::SetLineWidth(s_Data.LineWidth);
                RenderCommand::DrawLines(drawCall.VertexArray, drawCall.IndexCount);
            }
            else
            {
                // No additional handling required.
            }

            ++s_Data.Stats.DrawCalls;
        }
    }

    void Renderer2D::DrawUIShape(glm::vec2 position, glm::vec2 size, const UIShape& shape, int entityID)
    {
        // Flush draws shapes first. A later panel must still cover earlier labels and images.
        if (!s_Data.Shapes.Takes(shape) || s_Data.QuadIndexCount > 0 || s_Data.TextIndexCount > 0)
        {
            NextBatch();
        }
        s_Data.Shapes.Append(position, size, shape, entityID);
        ++s_Data.Stats.QuadCount;
    }

    void Renderer2D::NextBatch()
    {
        Flush();
        StartBatch();
    }

    ShaderLibrary& Renderer2D::GetShaderLibrary()
    {
        return m_ShaderLibrary;
    }

    void Renderer2D::DrawQuad(const glm::vec2& position, const glm::vec2& size, const glm::vec4& color)
    {
        DrawQuad({ position.x, position.y, 0.0f }, size, color);
    }

    void Renderer2D::DrawQuad(const glm::vec3& position, const glm::vec2& size, const glm::vec4& color)
    {
        OLO_PROFILE_FUNCTION();

        glm::mat4 const transform = glm::translate(glm::mat4(1.0f), position) * glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f });

        DrawQuad(transform, color);
    }

    void Renderer2D::DrawQuad(const glm::vec2& position, const glm::vec2& size, const Ref<Texture2D>& texture, const f32 tilingFactor, const glm::vec4& tintColor)
    {
        DrawQuad({ position.x, position.y, 0.0f }, size, texture, tilingFactor, tintColor);
    }

    void Renderer2D::DrawQuad(const glm::vec3& position, const glm::vec2& size, const Ref<Texture2D>& texture, const f32 tilingFactor, const glm::vec4& tintColor)
    {
        OLO_PROFILE_FUNCTION();

        glm::mat4 const transform = glm::translate(glm::mat4(1.0f), position) * glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f });

        DrawQuad(transform, texture, tilingFactor, tintColor);
    }

    void Renderer2D::DrawQuad(const glm::mat4& transform, const glm::vec4& color, const int entityID)
    {
        OLO_PROFILE_FUNCTION();

        constexpr sizet quadVertexCount = 4;
        const f32 textureIndex = 0.0f; // White Texture
        constexpr glm::vec2 textureCoords[] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
        const f32 tilingFactor = 1.0f;

        if (s_Data.Shapes.Count() > 0 || s_Data.QuadIndexCount >= Renderer2DData::MaxIndices)
        {
            NextBatch();
        }

        // Bake vertices in render-relative space (issue #429): shift the model
        // matrix by -RenderOrigin so transform * local lands near 0 with the
        // fine local detail preserved, instead of being quantized at large
        // world coordinates. No-op near origin. See CameraRelative.h.
        const glm::mat4 relTransform = MakeModelRelative(transform, s_Data.RenderOrigin);

        for (sizet i = 0; i < quadVertexCount; ++i)
        {
            s_Data.QuadVertexBufferPtr->Position = relTransform * s_Data.QuadVertexPositions[i];
            s_Data.QuadVertexBufferPtr->Color = color;
            s_Data.QuadVertexBufferPtr->TexCoord = textureCoords[i];
            s_Data.QuadVertexBufferPtr->TexIndex = textureIndex;
            s_Data.QuadVertexBufferPtr->TilingFactor = tilingFactor;
            s_Data.QuadVertexBufferPtr->EncodeSRGB = 0.0f;
            s_Data.QuadVertexBufferPtr->EntityID = entityID;
            ++s_Data.QuadVertexBufferPtr;
        }

        s_Data.QuadIndexCount += 6;

        ++s_Data.Stats.QuadCount;
    }

    void Renderer2D::DrawQuad(const glm::mat4& transform, const Ref<Texture2D>& texture, const f32 tilingFactor, const glm::vec4& tintColor, const int entityID)
    {
        OLO_PROFILE_FUNCTION();

        constexpr sizet quadVertexCount = 4;
        constexpr glm::vec2 textureCoords[] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };

        if (s_Data.Shapes.Count() > 0 || s_Data.QuadIndexCount >= Renderer2DData::MaxIndices)
        {
            NextBatch();
        }

        f32 textureIndex = 0.0f;
        for (u32 i = 1; i < s_Data.TextureSlotIndex; ++i)
        {
            if (*s_Data.TextureSlots[i] == *texture)
            {
                textureIndex = static_cast<f32>(i);
                break;
            }
        }

        if (const f64 epsilon = 1e-5; std::abs(textureIndex - 0.0f) < epsilon)
        {
            if (s_Data.TextureSlotIndex >= Renderer2DData::MaxTextureSlots)
            {
                NextBatch();
            }

            textureIndex = static_cast<f32>(s_Data.TextureSlotIndex);
            s_Data.TextureSlots[s_Data.TextureSlotIndex] = texture;
            ++s_Data.TextureSlotIndex;
        }

        // Bake in render-relative space (issue #429) — see the color-only
        // DrawQuad overload above for the rationale. No-op near origin.
        const glm::mat4 relTransform = MakeModelRelative(transform, s_Data.RenderOrigin);

        for (sizet i = 0; i < quadVertexCount; ++i)
        {
            s_Data.QuadVertexBufferPtr->Position = relTransform * s_Data.QuadVertexPositions[i];
            s_Data.QuadVertexBufferPtr->Color = tintColor;
            s_Data.QuadVertexBufferPtr->TexCoord = textureCoords[i];
            s_Data.QuadVertexBufferPtr->TexIndex = textureIndex;
            s_Data.QuadVertexBufferPtr->TilingFactor = tilingFactor;
            s_Data.QuadVertexBufferPtr->EncodeSRGB = 0.0f;
            s_Data.QuadVertexBufferPtr->EntityID = entityID;
            ++s_Data.QuadVertexBufferPtr;
        }

        s_Data.QuadIndexCount += 6;

        ++s_Data.Stats.QuadCount;
    }

    void Renderer2D::DrawQuad(const glm::mat4& transform, const Ref<Texture2D>& texture, const glm::vec2& uvMin, const glm::vec2& uvMax, const glm::vec4& tintColor, const int entityID, const bool encodeSRGB)
    {
        OLO_PROFILE_FUNCTION();

        constexpr sizet quadVertexCount = 4;
        const glm::vec2 textureCoords[] = {
            { uvMin.x, uvMin.y },
            { uvMax.x, uvMin.y },
            { uvMax.x, uvMax.y },
            { uvMin.x, uvMax.y }
        };

        if (s_Data.Shapes.Count() > 0 || s_Data.QuadIndexCount >= Renderer2DData::MaxIndices)
        {
            NextBatch();
        }

        f32 textureIndex = 0.0f;
        for (u32 i = 1; i < s_Data.TextureSlotIndex; ++i)
        {
            if (*s_Data.TextureSlots[i] == *texture)
            {
                textureIndex = static_cast<f32>(i);
                break;
            }
        }

        if (const f64 epsilon = 1e-5; std::abs(textureIndex - 0.0f) < epsilon)
        {
            if (s_Data.TextureSlotIndex >= Renderer2DData::MaxTextureSlots)
            {
                NextBatch();
            }

            textureIndex = static_cast<f32>(s_Data.TextureSlotIndex);
            s_Data.TextureSlots[s_Data.TextureSlotIndex] = texture;
            ++s_Data.TextureSlotIndex;
        }

        // Bake in render-relative space (issue #429) — see the color-only
        // DrawQuad overload above for the rationale. No-op near origin.
        const glm::mat4 relTransform = MakeModelRelative(transform, s_Data.RenderOrigin);

        for (sizet i = 0; i < quadVertexCount; ++i)
        {
            s_Data.QuadVertexBufferPtr->Position = relTransform * s_Data.QuadVertexPositions[i];
            s_Data.QuadVertexBufferPtr->Color = tintColor;
            s_Data.QuadVertexBufferPtr->TexCoord = textureCoords[i];
            s_Data.QuadVertexBufferPtr->TexIndex = textureIndex;
            s_Data.QuadVertexBufferPtr->TilingFactor = 1.0f;
            s_Data.QuadVertexBufferPtr->EncodeSRGB = encodeSRGB ? 1.0f : 0.0f;
            s_Data.QuadVertexBufferPtr->EntityID = entityID;
            ++s_Data.QuadVertexBufferPtr;
        }

        s_Data.QuadIndexCount += 6;

        ++s_Data.Stats.QuadCount;
    }

    void Renderer2D::DrawQuadVertices(const glm::vec3 positions[4], const glm::vec4 colors[4], const int entityID)
    {
        OLO_PROFILE_FUNCTION();

        constexpr f32 textureIndex = 0.0f; // White Texture
        constexpr glm::vec2 textureCoords[] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
        constexpr f32 tilingFactor = 1.0f;

        if (s_Data.Shapes.Count() > 0 || s_Data.QuadIndexCount >= Renderer2DData::MaxIndices)
        {
            NextBatch();
        }

        for (sizet i = 0; i < 4; ++i)
        {
            // Explicit world positions: shift into render-relative space
            // (issue #429). No-op near origin. See CameraRelative.h.
            s_Data.QuadVertexBufferPtr->Position = MakePositionRelative(positions[i], s_Data.RenderOrigin);
            s_Data.QuadVertexBufferPtr->Color = colors[i];
            s_Data.QuadVertexBufferPtr->TexCoord = textureCoords[i];
            s_Data.QuadVertexBufferPtr->TexIndex = textureIndex;
            s_Data.QuadVertexBufferPtr->TilingFactor = tilingFactor;
            s_Data.QuadVertexBufferPtr->EncodeSRGB = 0.0f;
            s_Data.QuadVertexBufferPtr->EntityID = entityID;
            ++s_Data.QuadVertexBufferPtr;
        }

        s_Data.QuadIndexCount += 6;
        ++s_Data.Stats.QuadCount;
    }

    void Renderer2D::DrawQuadVertices(const glm::vec3 positions[4], const glm::vec4 colors[4],
                                      const glm::vec2 texCoords[4], const Ref<Texture2D>& texture, const int entityID)
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.Shapes.Count() > 0 || s_Data.QuadIndexCount >= Renderer2DData::MaxIndices)
        {
            NextBatch();
        }

        f32 textureIndex = 0.0f;
        for (u32 i = 1; i < s_Data.TextureSlotIndex; ++i)
        {
            if (*s_Data.TextureSlots[i] == *texture)
            {
                textureIndex = static_cast<f32>(i);
                break;
            }
        }

        // textureIndex == 0.0f is the "no match found in the loop above" sentinel.
        // Bit-exact comparison because the loop assigns from integer indices —
        // 0.0f appears only when nothing was assigned (see cpp-coding-quality §2a).
        if (constexpr f32 noTextureSlotSentinel = 0.0f; Math::BitwiseEqual(textureIndex, noTextureSlotSentinel))
        {
            if (s_Data.TextureSlotIndex >= Renderer2DData::MaxTextureSlots)
            {
                NextBatch();
            }
            textureIndex = static_cast<f32>(s_Data.TextureSlotIndex);
            s_Data.TextureSlots[s_Data.TextureSlotIndex] = texture;
            ++s_Data.TextureSlotIndex;
        }

        constexpr f32 tilingFactor = 1.0f;

        for (sizet i = 0; i < 4; ++i)
        {
            // Explicit world positions: shift into render-relative space
            // (issue #429). No-op near origin. See CameraRelative.h.
            s_Data.QuadVertexBufferPtr->Position = MakePositionRelative(positions[i], s_Data.RenderOrigin);
            s_Data.QuadVertexBufferPtr->Color = colors[i];
            s_Data.QuadVertexBufferPtr->TexCoord = texCoords[i];
            s_Data.QuadVertexBufferPtr->TexIndex = textureIndex;
            s_Data.QuadVertexBufferPtr->TilingFactor = tilingFactor;
            s_Data.QuadVertexBufferPtr->EncodeSRGB = 0.0f;
            s_Data.QuadVertexBufferPtr->EntityID = entityID;
            ++s_Data.QuadVertexBufferPtr;
        }

        s_Data.QuadIndexCount += 6;
        ++s_Data.Stats.QuadCount;
    }

    void Renderer2D::DrawPolygon(const std::vector<glm::vec3>& vertices, const glm::vec4& color, int entityID)
    {
        OLO_PROFILE_FUNCTION();

        if (vertices.size() < 3)
        {
            // A polygon must have at least 3 vertices
            return;
        }

        if (s_Data.PolygonVertexCount + vertices.size() >= Renderer2DData::MaxVertices)
        {
            NextBatch();
        }

        for (const auto& vertex : vertices)
        {
            // Explicit world positions: shift into render-relative space
            // (issue #429). No-op near origin. See CameraRelative.h.
            s_Data.PolygonVertexBufferPtr->Position = MakePositionRelative(vertex, s_Data.RenderOrigin);
            s_Data.PolygonVertexBufferPtr->Color = color;
            s_Data.PolygonVertexBufferPtr->EntityID = entityID;
            ++s_Data.PolygonVertexBufferPtr;
        }

        s_Data.PolygonVertexCount += static_cast<u32>(vertices.size());
        ++s_Data.Stats.QuadCount; // Update stats (optional)
    }

    void Renderer2D::DrawRotatedQuad(const glm::vec2& position, const glm::vec2& size, const f32 rotation, const glm::vec4& color)
    {
        DrawRotatedQuad({ position.x, position.y, 0.0f }, size, rotation, color);
    }

    void Renderer2D::DrawRotatedQuad(const glm::vec3& position, const glm::vec2& size, const f32 rotation, const glm::vec4& color)
    {
        OLO_PROFILE_FUNCTION();

        glm::mat4 const transform = glm::translate(glm::mat4(1.0f), position) * glm::rotate(glm::mat4(1.0f), glm::radians(rotation), { 0.0f, 0.0f, 1.0f }) * glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f });

        DrawQuad(transform, color);
    }

    void Renderer2D::DrawRotatedQuad(const glm::vec2& position, const glm::vec2& size, const f32 rotation, const Ref<Texture2D>& texture, const f32 tilingFactor, const glm::vec4& tintColor)
    {
        DrawRotatedQuad({ position.x, position.y, 0.0f }, size, rotation, texture, tilingFactor, tintColor);
    }

    void Renderer2D::DrawRotatedQuad(const glm::vec3& position, const glm::vec2& size, const f32 rotation, const Ref<Texture2D>& texture, const f32 tilingFactor, const glm::vec4& tintColor)
    {
        OLO_PROFILE_FUNCTION();

        glm::mat4 const transform = glm::translate(glm::mat4(1.0f), position) * glm::rotate(glm::mat4(1.0f), glm::radians(rotation), { 0.0f, 0.0f, 1.0f }) * glm::scale(glm::mat4(1.0f), { size.x, size.y, 1.0f });

        DrawQuad(transform, texture, tilingFactor, tintColor);
    }

    void Renderer2D::DrawCircle(const glm::mat4& transform, const glm::vec4& color, const f32 thickness /*= 1.0f*/, const f32 fade /*= 0.005f*/, const int entityID /*= -1*/)
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.CircleIndexCount >= Renderer2DData::MaxIndices)
        {
            NextBatch();
        }

        // Bake the (misnamed) WorldPosition in render-relative space (issue
        // #429): shift the model matrix by -RenderOrigin. LocalPosition is the
        // origin-independent ring coordinate the fragment shader integrates, so
        // it is untouched. No-op near origin. See CameraRelative.h.
        const glm::mat4 relTransform = MakeModelRelative(transform, s_Data.RenderOrigin);

        for (auto const& QuadVertexPosition : s_Data.QuadVertexPositions)
        {
            s_Data.CircleVertexBufferPtr->WorldPosition = relTransform * QuadVertexPosition;
            s_Data.CircleVertexBufferPtr->LocalPosition = QuadVertexPosition * 2.0f;
            s_Data.CircleVertexBufferPtr->Color = color;
            s_Data.CircleVertexBufferPtr->Thickness = thickness;
            s_Data.CircleVertexBufferPtr->Fade = fade;
            s_Data.CircleVertexBufferPtr->EntityID = entityID;
            ++s_Data.CircleVertexBufferPtr;
        }

        s_Data.CircleIndexCount += 6;

        ++s_Data.Stats.QuadCount;
    }

    void Renderer2D::DrawLineImpl(const glm::vec3& p0, const glm::vec3& p1, const glm::vec4& color, const int entityID)
    {
        // Endpoints are already render-relative (issue #429): the public
        // DrawLine subtracts the origin from world-space endpoints; the
        // transform-baked DrawRect(mat4) bakes relative and passes through here.
        s_Data.LineVertexBufferPtr->Position = p0;
        s_Data.LineVertexBufferPtr->Color = color;
        s_Data.LineVertexBufferPtr->EntityID = entityID;
        ++s_Data.LineVertexBufferPtr;

        s_Data.LineVertexBufferPtr->Position = p1;
        s_Data.LineVertexBufferPtr->Color = color;
        s_Data.LineVertexBufferPtr->EntityID = entityID;
        ++s_Data.LineVertexBufferPtr;

        s_Data.LineVertexCount += 2;
    }

    void Renderer2D::DrawLine(const glm::vec3& p0, const glm::vec3& p1, const glm::vec4& color, const int entityID)
    {
        // World-space endpoints: shift into render-relative space (issue #429).
        // No-op near origin. See CameraRelative.h.
        DrawLineImpl(MakePositionRelative(p0, s_Data.RenderOrigin),
                     MakePositionRelative(p1, s_Data.RenderOrigin), color, entityID);
    }

    void Renderer2D::DrawRect(const glm::vec3& position, const glm::vec2& size, const glm::vec4& color, const int entityID)
    {
        const auto p0 = glm::vec3(position.x - (size.x * 0.5f), position.y - (size.y * 0.5f), position.z);
        const auto p1 = glm::vec3(position.x + (size.x * 0.5f), position.y - (size.y * 0.5f), position.z);
        const auto p2 = glm::vec3(position.x + (size.x * 0.5f), position.y + (size.y * 0.5f), position.z);
        const auto p3 = glm::vec3(position.x - (size.x * 0.5f), position.y + (size.y * 0.5f), position.z);

        DrawLine(p0, p1, color, entityID);
        DrawLine(p1, p2, color, entityID);
        DrawLine(p2, p3, color, entityID);
        DrawLine(p3, p0, color, entityID);
    }

    void Renderer2D::DrawRect(const glm::mat4& transform, const glm::vec4& color, const int entityID)
    {
        // Bake the corners in render-relative space (issue #429): shift the
        // model matrix by -RenderOrigin so the corner offsets survive at large
        // world coordinates, then feed the already-relative corners straight to
        // DrawLineImpl (not the public DrawLine, which would subtract the origin
        // a second time). No-op near origin. See CameraRelative.h.
        const glm::mat4 relTransform = MakeModelRelative(transform, s_Data.RenderOrigin);

        glm::vec3 lineVertices[4]{};
        for (sizet i = 0; i < 4; ++i)
        {
            lineVertices[i] = relTransform * s_Data.QuadVertexPositions[i];
        }

        DrawLineImpl(lineVertices[0], lineVertices[1], color, entityID);
        DrawLineImpl(lineVertices[1], lineVertices[2], color, entityID);
        DrawLineImpl(lineVertices[2], lineVertices[3], color, entityID);
        DrawLineImpl(lineVertices[3], lineVertices[0], color, entityID);
    }

    void Renderer2D::DrawSprite(const glm::mat4& transform, SpriteRendererComponent const& src, const int entityID)
    {
        if (src.Texture)
        {
            DrawQuad(transform, src.Texture, src.TilingFactor, src.Color, entityID);
        }
        else
        {
            DrawQuad(transform, src.Color, entityID);
        }
    }

    void Renderer2D::DrawString(const std::string& string, Ref<Font> font, const glm::mat4& transform, const TextParams& textParams, int entityID)
    {
        OLO_PROFILE_FUNCTION();

        const auto* slugData = font->GetSlugData();
        if (!slugData)
        {
            return;
        }

        // Bake glyph quads in render-relative space (issue #429): shift the text
        // block's model matrix by -RenderOrigin so glyph geometry lands near 0
        // with sub-pixel detail intact instead of quantized at large world
        // coordinates. No-op near origin. See CameraRelative.h.
        const glm::mat4 relTransform = MakeModelRelative(transform, s_Data.RenderOrigin);

        const auto& metrics = slugData->Metrics;

        // Store Slug textures for the flush pass.
        // Flush text batch if font changed (different textures) to avoid
        // earlier vertices sampling the wrong font's textures.
        auto curveTexture = font->GetCurveTexture();
        auto bandTexture = font->GetBandTexture();
        if (s_Data.TextIndexCount > 0 && (s_Data.SlugCurveTexture != curveTexture || s_Data.SlugBandTexture != bandTexture))
        {
            NextBatch();
        }
        s_Data.SlugCurveTexture = curveTexture;
        s_Data.SlugBandTexture = bandTexture;

        const auto metricSpan = static_cast<double>(metrics.AscenderY - metrics.DescenderY);
        const double fsScale = std::abs(metricSpan) > 1e-6 ? (1.0 / metricSpan) : 1.0;

        const auto* spaceGlyph = slugData->GetGlyph(' ');
        const f32 spaceGlyphAdvance = spaceGlyph ? spaceGlyph->AdvanceWidth : 0.25f;

        // textParams.RightToLeft is wired through from the active locale
        // via LocalizationSystem, but visual reversal is NOT applied here —
        // doing it correctly requires the Unicode Bidirectional Algorithm
        // for mixed-direction text and glyph joining for Arabic, neither of
        // which we ship. The field is currently a documented no-op that
        // future BiDi work can hang itself on.
        (void)textParams.RightToLeft;

        // Codepoint → (sourceFont, glyph) resolver. Returns the primary font's
        // glyph when present, else walks the fallback chain. When a fallback
        // hits, the emit loop swaps Slug textures to that font's atlas before
        // pushing geometry — a `NextBatch()` flush bounded per font change.
        const Font* primaryFont = font.Raw();
        const auto resolveGlyph = [primaryFont](u32 cp) -> Font::GlyphLookup
        {
            return primaryFont ? primaryFont->FindGlyphWithFallback(cp) : Font::GlyphLookup{};
        };

        // Per-codepoint advance helper. When both `cp` and `next` resolve
        // against the primary font we honour the kerning pair; cross-font
        // pairs fall back to the source font's `AdvanceWidth` (kerning across
        // fonts isn't meaningfully defined).
        const auto resolveAdvance = [&spaceGlyphAdvance, &primaryFont, &resolveGlyph, &slugData](u32 cp, u32 next, const Font::GlyphLookup& lookup) -> f32
        {
            if (!lookup.Glyph)
                return spaceGlyphAdvance;
            if (lookup.SourceFont == primaryFont && next != 0u)
            {
                if (auto nextLookup = resolveGlyph(next); nextLookup.SourceFont == primaryFont)
                    return slugData->GetAdvance(cp, next);
            }
            return lookup.Glyph->AdvanceWidth;
        };

        // Small margin to expand glyph bounding box (prevents edge clipping).
        constexpr f32 kGlyphMargin = 0.02f;

        // First pass: compute word-wrap line breaks when MaxWidth > 0.
        // Iteration is over Unicode codepoints, not raw bytes — the glyph
        // map is keyed by codepoint, and the cursor advance must be charged
        // exactly once per visible character regardless of UTF-8 length.
        // Wrap-break / lastSpace positions are still BYTE indices because
        // codepoint boundaries always coincide with byte boundaries, and
        // the render-pass second loop indexes the same string by byte too.
        const auto peekNextCodepoint = [&string](sizet pos) -> u32
        {
            if (pos >= string.size())
                return 0u;
            u32 cp = 0;
            sizet adv = 0;
            UTF8::DecodeCodepoint(string, pos, cp, adv);
            return cp;
        };

        std::vector<sizet> wrapBreaks;
        std::vector<bool> wrapIsMidWord;
        if (textParams.MaxWidth > 0.0f)
        {
            double wx = 0.0;
            sizet lastSpace = std::string::npos;
            sizet i = 0;
            while (i < string.size())
            {
                u32 character = 0;
                sizet adv = 0;
                UTF8::DecodeCodepoint(string, i, character, adv);
                const sizet next = i + adv;

                if (character == '\n' || character == '\r')
                {
                    wx = 0.0;
                    lastSpace = std::string::npos;
                    i = next;
                    continue;
                }

                if (character == ' ')
                {
                    lastSpace = i;
                    f32 advance = spaceGlyphAdvance;
                    if (next < string.size())
                        advance = slugData->GetAdvance(character, peekNextCodepoint(next));
                    wx += (fsScale * advance) + textParams.Kerning;
                    i = next;
                    continue;
                }

                if (character == '\t')
                {
                    lastSpace = i;
                    wx += 4.0 * ((fsScale * spaceGlyphAdvance) + textParams.Kerning);
                    i = next;
                    continue;
                }

                auto lookup = resolveGlyph(character);
                if (!lookup.Glyph)
                    lookup = resolveGlyph('?');
                if (!lookup.Glyph)
                {
                    i = next;
                    continue;
                }
                const auto* glyph = lookup.Glyph;

                if (f32 quadMaxX = glyph->PlaneBoundsRight * static_cast<f32>(fsScale) + static_cast<f32>(wx); quadMaxX > textParams.MaxWidth)
                {
                    if (lastSpace != std::string::npos)
                    {
                        wrapBreaks.push_back(lastSpace);
                        wrapIsMidWord.push_back(false);
                        i = lastSpace;
                        lastSpace = std::string::npos;
                        wx = 0.0;
                        // Restart loop from the space position; the next
                        // iteration will re-decode and skip past it.
                        continue;
                    }

                    wrapBreaks.push_back(i);
                    wrapIsMidWord.push_back(true);
                    lastSpace = std::string::npos;
                    wx = 0.0;
                }

                const u32 nextCp = (next < string.size()) ? peekNextCodepoint(next) : 0u;
                f32 advance = resolveAdvance(character, nextCp, lookup);
                wx += (fsScale * advance) + textParams.Kerning;
                i = next;
            }
        }

        // Second pass: render with wrap breaks. Same UTF-8 iteration rules
        // as the first pass — `wrapBreaks` holds byte indices that fall on
        // codepoint boundaries by construction.
        sizet wrapIdx = 0;
        double x = 0.0;
        double y = 0.0;

        sizet i = 0;
        while (i < string.size())
        {
            u32 character = 0;
            sizet adv = 0;
            UTF8::DecodeCodepoint(string, i, character, adv);
            const sizet next = i + adv;

            if (wrapIdx < wrapBreaks.size() && i == wrapBreaks[wrapIdx])
            {
                x = 0;
                y -= (fsScale * metrics.LineHeight) + textParams.LineSpacing;
                bool midWord = wrapIsMidWord[wrapIdx];
                ++wrapIdx;
                if (!midWord)
                {
                    i = next;
                    continue;
                }
            }

            if (character == '\r')
            {
                i = next;
                continue;
            }

            if (character == '\n')
            {
                x = 0;
                y -= (fsScale * metrics.LineHeight) + textParams.LineSpacing;
                i = next;
                continue;
            }

            if (character == ' ')
            {
                f32 advance = spaceGlyphAdvance;
                if (next < string.size())
                    advance = slugData->GetAdvance(character, peekNextCodepoint(next));
                x += (fsScale * advance) + textParams.Kerning;
                i = next;
                continue;
            }

            if (character == '\t')
            {
                x += 4.0f * ((fsScale * spaceGlyphAdvance) + textParams.Kerning);
                i = next;
                continue;
            }

            auto lookup = resolveGlyph(character);
            if (!lookup.Glyph)
                lookup = resolveGlyph('?');
            if (!lookup.Glyph)
            {
                i = next;
                continue;
            }
            const auto* glyph = lookup.Glyph;
            const u32 nextCp = (next < string.size()) ? peekNextCodepoint(next) : 0u;

            // Only emit geometry for glyphs with Slug curve data.
            if (!glyph->HasCurves)
            {
                if (next < string.size())
                {
                    f32 advance = resolveAdvance(character, nextCp, lookup);
                    x += (fsScale * advance) + textParams.Kerning;
                }
                i = next;
                continue;
            }

            // Atlas swap for fallback-font glyphs: the per-glyph render data
            // is sampled against a *specific* font's curve/band textures, so
            // we flush the current batch and rebind whenever the source font
            // changes mid-string. The common single-script case never
            // triggers this branch — only mixed scripts (e.g. Latin + CJK).
            if (lookup.SourceFont && lookup.SourceFont != primaryFont)
            {
                auto fallbackCurve = lookup.SourceFont->GetCurveTexture();
                auto fallbackBand = lookup.SourceFont->GetBandTexture();
                if (s_Data.TextIndexCount > 0 && (s_Data.SlugCurveTexture != fallbackCurve || s_Data.SlugBandTexture != fallbackBand))
                    NextBatch();
                s_Data.SlugCurveTexture = fallbackCurve;
                s_Data.SlugBandTexture = fallbackBand;
            }
            else if (lookup.SourceFont == primaryFont)
            {
                // Bouncing back to the primary after a fallback run requires
                // the same flush, otherwise primary glyphs would sample the
                // fallback atlas they're still bound to.
                if (s_Data.TextIndexCount > 0 && (s_Data.SlugCurveTexture != curveTexture || s_Data.SlugBandTexture != bandTexture))
                    NextBatch();
                s_Data.SlugCurveTexture = curveTexture;
                s_Data.SlugBandTexture = bandTexture;
            }
            else
            {
                // No additional handling required.
            }

            const auto& rd = glyph->RenderData;

            // Compute glyph quad in text space (with margin for edge coverage).
            glm::vec2 quadMin(glyph->PlaneBoundsLeft - kGlyphMargin, glyph->PlaneBoundsBottom - kGlyphMargin);
            glm::vec2 quadMax(glyph->PlaneBoundsRight + kGlyphMargin, glyph->PlaneBoundsTop + kGlyphMargin);

            // Em-space sample coordinates (what the fragment shader uses for the algorithm).
            auto emMin = quadMin;
            auto emMax = quadMax;

            quadMin *= static_cast<f32>(fsScale);
            quadMax *= static_cast<f32>(fsScale);
            quadMin += glm::vec2(x, y);
            quadMax += glm::vec2(x, y);

            // Flush text batch if full.
            if (s_Data.TextIndexCount + 6 > Renderer2DData::MaxIndices)
                NextBatch();

            // Pack per-glyph data into vertex attributes.
            auto bandTransform = glm::vec4(rd.BandScaleX, rd.BandScaleY, rd.BandOffsetX, rd.BandOffsetY);
            auto glyphData = glm::ivec4(
                static_cast<int>(rd.BandTextureX),
                static_cast<int>(rd.BandTextureY),
                static_cast<int>(rd.VBandCount > 0 ? rd.VBandCount - 1 : 0),
                static_cast<int>(rd.HBandCount > 0 ? rd.HBandCount - 1 : 0));

            // Vertex order must match QuadVertexPositions: BL, BR, TR, TL
            // so the shared index buffer {0,1,2, 2,3,0} produces +Z front faces.

            // v0: Bottom-left
            s_Data.TextVertexBufferPtr->Position = relTransform * glm::vec4(quadMin, 0.0f, 1.0f);
            s_Data.TextVertexBufferPtr->Color = textParams.Color;
            s_Data.TextVertexBufferPtr->TexCoord = emMin;
            s_Data.TextVertexBufferPtr->BandTransform = bandTransform;
            s_Data.TextVertexBufferPtr->GlyphData = glyphData;
            s_Data.TextVertexBufferPtr->EntityID = entityID;
            ++s_Data.TextVertexBufferPtr;

            // v1: Bottom-right
            s_Data.TextVertexBufferPtr->Position = relTransform * glm::vec4(quadMax.x, quadMin.y, 0.0f, 1.0f);
            s_Data.TextVertexBufferPtr->Color = textParams.Color;
            s_Data.TextVertexBufferPtr->TexCoord = { emMax.x, emMin.y };
            s_Data.TextVertexBufferPtr->BandTransform = bandTransform;
            s_Data.TextVertexBufferPtr->GlyphData = glyphData;
            s_Data.TextVertexBufferPtr->EntityID = entityID;
            ++s_Data.TextVertexBufferPtr;

            // v2: Top-right
            s_Data.TextVertexBufferPtr->Position = relTransform * glm::vec4(quadMax, 0.0f, 1.0f);
            s_Data.TextVertexBufferPtr->Color = textParams.Color;
            s_Data.TextVertexBufferPtr->TexCoord = emMax;
            s_Data.TextVertexBufferPtr->BandTransform = bandTransform;
            s_Data.TextVertexBufferPtr->GlyphData = glyphData;
            s_Data.TextVertexBufferPtr->EntityID = entityID;
            ++s_Data.TextVertexBufferPtr;

            // v3: Top-left
            s_Data.TextVertexBufferPtr->Position = relTransform * glm::vec4(quadMin.x, quadMax.y, 0.0f, 1.0f);
            s_Data.TextVertexBufferPtr->Color = textParams.Color;
            s_Data.TextVertexBufferPtr->TexCoord = { emMin.x, emMax.y };
            s_Data.TextVertexBufferPtr->BandTransform = bandTransform;
            s_Data.TextVertexBufferPtr->GlyphData = glyphData;
            s_Data.TextVertexBufferPtr->EntityID = entityID;
            ++s_Data.TextVertexBufferPtr;

            s_Data.TextIndexCount += 6;
            ++s_Data.Stats.QuadCount;

            f32 advance = resolveAdvance(character, nextCp, lookup);
            x += (fsScale * advance) + textParams.Kerning;
            i = next;
        }
    }

    void Renderer2D::DrawString(const std::string& string, const glm::mat4& transform, const TextComponent& component, int entityID)
    {
        // Currently TextComponent carries no per-entity RTL flag — the
        // localization layer threads direction via the active locale,
        // which a future RTL pass will read off LocalizationManager at
        // emit time. Default to false here so existing scenes render
        // unchanged.
        TextParams params{ component.Color, component.Kerning, component.LineSpacing, component.MaxWidth, /*RightToLeft*/ false };
        DrawString(string, component.FontAsset, transform, params, entityID);
    }

    f32 Renderer2D::GetLineWidth()
    {
        return s_Data.LineWidth;
    }

    void Renderer2D::SetLineWidth(const f32 width)
    {
        s_Data.LineWidth = width;
    }

    void Renderer2D::SetCameraRelativeEnabled(const bool enabled)
    {
        s_Data.CameraRelativeEnabled = enabled;
    }

    bool Renderer2D::IsCameraRelativeEnabled()
    {
        return s_Data.CameraRelativeEnabled;
    }

    void Renderer2D::ResetStats()
    {
        std::memset(&s_Data.Stats, 0, sizeof(Statistics));
    }

    [[nodiscard("Store this!")]] Renderer2D::Statistics Renderer2D::GetStats()
    {
        return s_Data.Stats;
    }
} // namespace OloEngine
