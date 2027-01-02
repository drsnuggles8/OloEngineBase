#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "ParticleBatchRenderer.h"
#include "OloEngine/Particle/GPUParticleSystem.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"

#include <glm/gtc/matrix_transform.hpp>
#include <memory>
#include <string>
#include <unordered_set>

namespace OloEngine
{
    struct ParticleBatchData
    {
        static constexpr u32 MaxInstances = 10000;

        Ref<VertexArray> VAO;
        Ref<VertexBuffer> QuadVBO;     // Unit quad vertices (per-vertex)
        Ref<VertexBuffer> InstanceVBO; // Per-instance data
        Ref<Shader> ParticleShader;
        Ref<Shader> ParticleShaderOIT; // weighted-blended OIT variant
        bool UseOITShader = false;     // Set by ParticleRenderPass when OIT is active for this frame

        std::unique_ptr<ParticleInstance[]> InstanceBase;
        ParticleInstance* InstancePtr = nullptr;
        u32 InstanceCount = 0;

        Ref<Texture2D> CurrentTexture;
        Ref<Texture2D> WhiteTexture;

        Ref<UniformBuffer> CameraUBO;

        // The WHOLE camera block the particle shaders declare (`Camera`, the
        // engine camera layout: they read u_PrevViewProjection and u_JitterUV
        // for their velocity output). This used to be one mat4 in a 64-byte
        // buffer under a 384-byte block, so those two members were read past
        // the end of the buffer: undefined on OpenGL, the neighbouring arena
        // bytes on Vulkan. Found by the uniform block contract (issue #1330).
        using CameraData = ShaderBindingLayout::CameraUBO;
        CameraData CameraBuffer{};

        glm::vec3 CameraRight{};
        glm::vec3 CameraUp{};

        // Particle params UBO (binding 2, std140 layout)
        // Must match the ParticleParams uniform block in the shaders
        struct ParticleParamsData
        {
            glm::vec3 CameraRight{};         // offset 0  (align 16)
            f32 Pad0{};                      // offset 12
            glm::vec3 CameraUp{};            // offset 16 (align 16)
            i32 HasTexture = 0;              // offset 28
            i32 SoftParticlesEnabled = 0;    // offset 32
            f32 SoftParticleDistance = 1.0f; // offset 36
            f32 NearClip = 0.1f;             // offset 40
            f32 FarClip = 1000.0f;           // offset 44
            glm::vec2 ViewportSize{};        // offset 48 (align 8)
            f32 StreakSeconds = 0.0f;        // offset 56 (GPU billboards only)
            f32 Pad1{};                      // offset 60 (pad to 64)
        };
        static_assert(sizeof(ParticleParamsData) == 64, "ParticleParamsData must be 64 bytes for std140");

        Ref<UniformBuffer> ParticleParamsUBO;
        ParticleParamsData ParticleParamsBuffer;

        // Soft particle state
        SoftParticleParams SoftParams;

        // Mesh particle resources
        Ref<Shader> MeshParticleShader;
        Ref<UniformBuffer> MeshInstanceUBO;
        std::vector<Ref<UniformBuffer>> MeshRecordingUploads;

        // Trail rendering resources
        static constexpr u32 MaxTrailQuads = 10000;
        static constexpr u32 MaxTrailVertices = MaxTrailQuads * 4;
        static constexpr u32 MaxTrailIndices = MaxTrailQuads * 6;

        Ref<VertexArray> TrailVAO;
        Ref<VertexBuffer> TrailVBO;
        Ref<Shader> TrailShader;

        std::unique_ptr<TrailVertex[]> TrailVertexBase;
        TrailVertex* TrailVertexPtr = nullptr;
        u32 TrailQuadCount = 0;

        Ref<Texture2D> CurrentTrailTexture;

        // GPU billboard resources
        Ref<VertexArray> GPUVAO;
        Ref<Shader> GPUBillboardShader;
        // The WB-OIT variants of the GPU billboard, trail and mesh shaders
        // (#1417), used while the particle pass is in OIT mode. Without them
        // those particles wrote the scene-colour outputs into the OIT targets
        // and OITResolve discarded every one of their pixels.
        Ref<Shader> GPUBillboardShaderOIT;
        Ref<Shader> TrailShaderOIT;
        Ref<Shader> MeshParticleShaderOIT;

        ParticleBatchRenderer::Statistics Stats;
    };

    static ParticleBatchData s_Data;

    void ParticleBatchRenderer::Init()
    {
        OLO_PROFILE_FUNCTION();

        s_Data.VAO = VertexArray::Create();

        // Unit quad: 4 vertices with 2D positions (centered at origin, size 1x1)
        f32 quadVertices[] = {
            -0.5f, -0.5f, // bottom-left
            0.5f, -0.5f,  // bottom-right
            0.5f, 0.5f,   // top-right
            -0.5f, 0.5f   // top-left
        };

        s_Data.QuadVBO = VertexBuffer::Create(quadVertices, sizeof(quadVertices));
        s_Data.QuadVBO->SetLayout({ { ShaderDataType::Float2, "a_QuadPos" } });
        s_Data.VAO->AddVertexBuffer(s_Data.QuadVBO);

        // Index buffer for the unit quad (two triangles)
        u32 indices[] = { 0, 1, 2, 2, 3, 0 };
        auto indexBuffer = IndexBuffer::Create(indices, 6);
        s_Data.VAO->SetIndexBuffer(indexBuffer);

        // Instance buffer (dynamic, per-instance data)
        s_Data.InstanceVBO = VertexBuffer::Create(ParticleBatchData::MaxInstances * sizeof(ParticleInstance));
        s_Data.InstanceVBO->SetLayout({ { ShaderDataType::Float4, "a_PositionSize" },
                                        { ShaderDataType::Float4, "a_Color" },
                                        { ShaderDataType::Float4, "a_UVRect" },
                                        { ShaderDataType::Float4, "a_VelocityRotation" },
                                        { ShaderDataType::Float, "a_StretchFactor" },
                                        { ShaderDataType::Int, "a_EntityID" },
                                        { ShaderDataType::Float4, "a_PrevPosition" },
                                        { ShaderDataType::Float, "a_PrevRotation" },
                                        { ShaderDataType::Float, "a_Pad0" } });
        s_Data.VAO->AddInstanceBuffer(s_Data.InstanceVBO);

        // CPU-side staging buffer
        s_Data.InstanceBase = std::make_unique<ParticleInstance[]>(ParticleBatchData::MaxInstances);

        // White texture for untextured particles
        s_Data.WhiteTexture = Texture2D::Create(TextureSpecification());
        u32 whiteTextureData = 0xffffffffU;
        s_Data.WhiteTexture->SetData(&whiteTextureData, sizeof(u32));

        // Load particle shader (both classic and OIT variants)
        s_Data.ParticleShader = Shader::Create("assets/shaders/Particle_Billboard.glsl");
        s_Data.ParticleShaderOIT = Shader::Create("assets/shaders/Particle_Billboard_OIT.glsl");

        // Camera UBO (binding 0, shared with other renderers)
        s_Data.CameraUBO = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA,
                                                 "CameraMatrices", "Camera");

        // Particle params UBO (binding 2)
        s_Data.ParticleParamsUBO = UniformBuffer::Create(sizeof(ParticleBatchData::ParticleParamsData), 2, "ParticleParams");

        // Mesh particle resources
        s_Data.MeshParticleShader = Shader::Create("assets/shaders/Particle_Mesh.glsl");
        s_Data.MeshParticleShaderOIT = Shader::Create("assets/shaders/Particle_Mesh_OIT.glsl");

        // UBO for single mesh particle instance data (binding 3)
        s_Data.MeshInstanceUBO = UniformBuffer::Create(sizeof(MeshParticleInstance), ShaderBindingLayout::UBO_PARTICLE_MESH_INSTANCE);

        // Trail rendering resources
        s_Data.TrailVAO = VertexArray::Create();

        s_Data.TrailVBO = VertexBuffer::Create(ParticleBatchData::MaxTrailVertices * sizeof(TrailVertex));
        s_Data.TrailVBO->SetLayout({ { ShaderDataType::Float3, "a_Position" },
                                     { ShaderDataType::Float4, "a_Color" },
                                     { ShaderDataType::Float2, "a_TexCoord" },
                                     { ShaderDataType::Int, "a_EntityID" } });
        s_Data.TrailVAO->AddVertexBuffer(s_Data.TrailVBO);

        // Pre-generate index buffer for trail quads (0-1-2, 2-3-0 pattern)
        auto trailIndices = std::make_unique<u32[]>(ParticleBatchData::MaxTrailIndices);
        for (u32 i = 0; i < ParticleBatchData::MaxTrailQuads; ++i)
        {
            u32 base = i * 4;
            u32 idx = i * 6;
            trailIndices[idx + 0] = base + 0;
            trailIndices[idx + 1] = base + 1;
            trailIndices[idx + 2] = base + 2;
            trailIndices[idx + 3] = base + 2;
            trailIndices[idx + 4] = base + 3;
            trailIndices[idx + 5] = base + 0;
        }
        auto trailIBO = IndexBuffer::Create(trailIndices.get(), ParticleBatchData::MaxTrailIndices);
        s_Data.TrailVAO->SetIndexBuffer(trailIBO);

        s_Data.TrailVertexBase = std::make_unique<TrailVertex[]>(ParticleBatchData::MaxTrailVertices);

        s_Data.TrailShader = Shader::Create("assets/shaders/Particle_Trail.glsl");
        s_Data.TrailShaderOIT = Shader::Create("assets/shaders/Particle_Trail_OIT.glsl");

        // GPU billboard VAO — only quad VBO, no instance buffer (particle data comes from SSBO)
        s_Data.GPUVAO = VertexArray::Create();
        {
            auto gpuQuadVBO = VertexBuffer::Create(quadVertices, sizeof(quadVertices));
            gpuQuadVBO->SetLayout({ { ShaderDataType::Float2, "a_QuadPos" } });
            s_Data.GPUVAO->AddVertexBuffer(gpuQuadVBO);
            s_Data.GPUVAO->SetIndexBuffer(indexBuffer);
        }

        // GPU billboard shader (reads particle data from SSBO)
        s_Data.GPUBillboardShader = Shader::Create("assets/shaders/Particle_Billboard_GPU.glsl");
        s_Data.GPUBillboardShaderOIT = Shader::Create("assets/shaders/Particle_Billboard_GPU_OIT.glsl");
    }

    void ParticleBatchRenderer::Shutdown()
    {
        s_Data.MeshRecordingUploads.clear();
        OLO_PROFILE_FUNCTION();

        s_Data.InstanceBase.reset();
        s_Data.InstancePtr = nullptr;

        s_Data.TrailVertexBase.reset();
        s_Data.TrailVertexPtr = nullptr;

        // Release every Ref<> field so the underlying GPU objects are
        // destroyed while the engine's static subsystems are still alive.
        // Without this the shaders / VAOs / UBOs survive in `s_Data` until
        // static-destruction-order tears down `ShaderResourceRegistry`'s
        // map first, and then `OpenGLShader::~OpenGLShader` triggers a
        // use-after-free trying to `Unregister(...)` against a destroyed
        // hash map.
        s_Data.VAO.Reset();
        s_Data.QuadVBO.Reset();
        s_Data.InstanceVBO.Reset();
        s_Data.ParticleShader.Reset();
        s_Data.ParticleShaderOIT.Reset();
        s_Data.CurrentTexture.Reset();
        s_Data.WhiteTexture.Reset();
        s_Data.CameraUBO.Reset();
        s_Data.ParticleParamsUBO.Reset();
        s_Data.MeshParticleShader.Reset();
        s_Data.MeshInstanceUBO.Reset();
        s_Data.TrailVAO.Reset();
        s_Data.TrailVBO.Reset();
        s_Data.TrailShader.Reset();
        s_Data.CurrentTrailTexture.Reset();
        s_Data.GPUVAO.Reset();
        s_Data.GPUBillboardShader.Reset();
        s_Data.GPUBillboardShaderOIT.Reset();
        s_Data.TrailShaderOIT.Reset();
        s_Data.MeshParticleShaderOIT.Reset();
    }

    namespace
    {
        // Fill and upload the particle camera block for `viewProjection`.
        //
        // Particles are drawn into a view's velocity target, so their camera
        // motion has to be measured against the same previous camera as
        // everything else in it: the caller hands that in as `history`. The
        // particle matrix itself is not jittered, hence a current jitter of
        // zero. A batch begun with no history (outside a frame, or for a
        // camera that is not the frame's) is its own history: no camera motion.
        //
        // The caller says which, because only the caller knows. This used to
        // be guessed from the dispatcher's view being the identity, which is
        // true before the first 3D frame and never again.
        void UploadCameraBlock(const glm::mat4& viewProjection, const ParticleCameraHistory* history)
        {
            auto& block = s_Data.CameraBuffer;
            block = {};
            // Both feed gl_Position, or are compared with what does, so they go through the
            // backend's projection seam like the scene's own camera. Without it Vulkan drew every
            // particle upside down: what fell in the world climbed in the picture.
            block.ViewProjection = RHI::AdjustProjectionForBackend(viewProjection);
            block.PrevViewProjection = RHI::AdjustProjectionForBackend(
                history != nullptr ? history->PrevViewProjection : viewProjection);
            block.JitterUV = history != nullptr ? glm::vec4(0.0f, 0.0f, history->PrevJitterUV) : glm::vec4(0.0f);
            s_Data.CameraUBO->SetData(&block, ShaderBindingLayout::CameraUBO::GetSize());
        }
    } // namespace

    ParticleCameraHistory ParticleBatchRenderer::MainViewHistory()
    {
        const DispatchView& view = CommandDispatch::GetView();
        return { .PrevViewProjection = view.PrevViewProjectionMatrix,
                 .PrevJitterUV = glm::vec2(view.JitterUV.z, view.JitterUV.w) };
    }

    void ParticleBatchRenderer::BeginBatch(const EditorCamera& camera, const ParticleCameraHistory* history)
    {
        OLO_PROFILE_FUNCTION();

        UploadCameraBlock(camera.GetViewProjection(), history);

        s_Data.CameraRight = camera.GetRightDirection();
        s_Data.CameraUp = camera.GetUpDirection();

        s_Data.Stats = {};
        StartNewBatch();

        // Reset trail state for the new frame
        s_Data.TrailQuadCount = 0;
        s_Data.TrailVertexPtr = s_Data.TrailVertexBase.get();
    }

    void ParticleBatchRenderer::BeginBatch(const Camera& camera, const glm::mat4& cameraTransform,
                                           const ParticleCameraHistory* history)
    {
        OLO_PROFILE_FUNCTION();

        UploadCameraBlock(camera.GetProjection() * glm::inverse(cameraTransform), history);

        // Extract camera right and up from the transform matrix columns
        s_Data.CameraRight = glm::normalize(glm::vec3(cameraTransform[0]));
        s_Data.CameraUp = glm::normalize(glm::vec3(cameraTransform[1]));

        s_Data.Stats = {};
        StartNewBatch();

        // Reset trail state for the new frame
        s_Data.TrailQuadCount = 0;
        s_Data.TrailVertexPtr = s_Data.TrailVertexBase.get();
    }

    void ParticleBatchRenderer::SetSoftParticleParams(const SoftParticleParams& params)
    {
        s_Data.SoftParams = params;
    }

    void ParticleBatchRenderer::Submit(const glm::vec3& position, f32 size, f32 rotation,
                                       const glm::vec4& color, const glm::vec4& uvRect,
                                       int entityID, const glm::vec3& prevPosition,
                                       f32 prevSize, f32 prevRotation)
    {
        if (s_Data.InstanceCount >= ParticleBatchData::MaxInstances)
        {
            Flush();
            StartNewBatch();
        }

        auto& inst = *s_Data.InstancePtr;
        inst.PositionSize = { position.x, position.y, position.z, size };
        inst.Color = color;
        inst.UVRect = uvRect;
        inst.VelocityRotation = { 0.0f, 0.0f, 0.0f, rotation };
        inst.StretchFactor = 0.0f;
        inst.EntityID = entityID;
        inst.PrevPosition = { prevPosition.x, prevPosition.y, prevPosition.z, prevSize };
        inst.PrevRotation = prevRotation;
        inst.Pad0 = 0.0f;

        ++s_Data.InstancePtr;
        ++s_Data.InstanceCount;
    }

    void ParticleBatchRenderer::SubmitStretched(const glm::vec3& position, f32 size,
                                                const glm::vec3& velocity, f32 stretchFactor,
                                                const glm::vec4& color, const glm::vec4& uvRect,
                                                int entityID, const glm::vec3& prevPosition,
                                                f32 prevSize, f32 prevRotation)
    {
        if (s_Data.InstanceCount >= ParticleBatchData::MaxInstances)
        {
            Flush();
            StartNewBatch();
        }

        auto& inst = *s_Data.InstancePtr;
        inst.PositionSize = { position.x, position.y, position.z, size };
        inst.Color = color;
        inst.UVRect = uvRect;
        inst.VelocityRotation = { velocity.x, velocity.y, velocity.z, 0.0f };
        inst.StretchFactor = stretchFactor;
        inst.EntityID = entityID;
        inst.PrevPosition = { prevPosition.x, prevPosition.y, prevPosition.z, prevSize };
        inst.PrevRotation = prevRotation;
        inst.Pad0 = 0.0f;

        ++s_Data.InstancePtr;
        ++s_Data.InstanceCount;
    }

    void ParticleBatchRenderer::SetTexture(const Ref<Texture2D>& texture)
    {
        const auto& newTex = texture ? texture : s_Data.WhiteTexture;

        if (s_Data.CurrentTexture && s_Data.CurrentTexture != newTex && s_Data.InstanceCount > 0)
        {
            Flush();
            StartNewBatch();
        }

        s_Data.CurrentTexture = newTex;
    }

    // Upload shared particle params UBO and rebind camera + params UBOs
    static void UploadParticleParams(bool hasTexture, f32 streakSeconds = 0.0f)
    {
        auto& params = s_Data.ParticleParamsBuffer;
        params.CameraRight = s_Data.CameraRight;
        params.CameraUp = s_Data.CameraUp;
        params.HasTexture = hasTexture ? 1 : 0;
        params.SoftParticlesEnabled = s_Data.SoftParams.Enabled ? 1 : 0;
        params.SoftParticleDistance = s_Data.SoftParams.Distance;
        params.NearClip = s_Data.SoftParams.NearClip;
        params.FarClip = s_Data.SoftParams.FarClip;
        params.ViewportSize = s_Data.SoftParams.ViewportSize;
        params.StreakSeconds = streakSeconds;
        s_Data.ParticleParamsUBO->SetData(&params, sizeof(params));

        // Re-bind UBOs (ScenePass CommandDispatch may overwrite binding points)
        s_Data.CameraUBO->Bind();
        s_Data.ParticleParamsUBO->Bind();
    }

    // Bind textures for particle rendering (slot 0 = diffuse, slot 1 = depth for soft particles)
    static void BindParticleTextures(bool hasTexture, RHI::ResourceHandle texture)
    {
        // Every caller binds its shader BEFORE calling this, which is what makes the
        // seam's IsBoundProgramBindless fork meaningful here (issue #691).
        //
        // Slot 0 is always an asset-owned texture (the particle atlas or the shared
        // white fallback) — Persistent. Slot 1 is MIXED: the soft-particle depth is
        // graph-resolved while the fallback is asset-owned, so it takes the
        // conservative FrameTransient. Persistent on a pooled target would memoise
        // an offset the planner can reassign; FrameTransient on an asset merely
        // re-mints a descriptor each frame. Only one of those errors is unsafe.
        HeapBinding::BindTextureOrOffset(0, hasTexture ? texture : s_Data.WhiteTexture->GetRHIHandle(),
                                         RHI::HeapSlotLifetime::Persistent);
        HeapBinding::BindTextureOrOffset(1,
                                         s_Data.SoftParams.Enabled
                                             ? s_Data.SoftParams.DepthTextureID
                                             : s_Data.WhiteTexture->GetRHIHandle(),
                                         RHI::HeapSlotLifetime::FrameTransient);
        // This function is the last texture setup before each of the four particle
        // draws, so the flush belongs here rather than repeated at every call site.
        HeapBinding::FlushOffsets();
    }

    void ParticleBatchRenderer::EndBatch()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.InstanceCount > 0)
        {
            Flush();
        }

        if (s_Data.TrailQuadCount > 0)
        {
            FlushTrails();
        }

        s_Data.CurrentTexture = nullptr;
        s_Data.CurrentTrailTexture = nullptr;
        s_Data.SoftParams = {};
    }

    namespace
    {
        // The shader a particle draw binds: its weighted-blended OIT variant
        // while the particle pass is in OIT mode, the scene-colour shader
        // otherwise. A MISSING OIT variant refuses the draw and says so once per
        // kind, rather than drawing the scene-colour outputs into the OIT
        // targets -- which OITResolve then discards, so the particles would
        // vanish with nothing in the log (#1417).
        [[nodiscard]] const Ref<Shader>* SelectParticleShader(bool oitMode, const Ref<Shader>& sceneColour,
                                                              const Ref<Shader>& oit, const char* kind)
        {
            if (!oitMode)
                return &sceneColour;
            if (oit)
                return &oit;
            static std::unordered_set<std::string> s_Reported;
            if (s_Reported.insert(kind).second)
            {
                OLO_CORE_ERROR("ParticleBatchRenderer: the weighted-blended OIT variant of the {} shader is not "
                               "loaded, so {} are not drawn while OIT is enabled",
                               kind, kind);
            }
            return nullptr;
        }
    } // namespace

    void ParticleBatchRenderer::SetOITMode(bool enabled)
    {
        s_Data.UseOITShader = enabled;
    }

    void ParticleBatchRenderer::DeclareDraws(RGBuilder& builder, const DrawTargetSignature& targets, const bool oit)
    {
        // Every program a particle system can draw with: which of them a frame
        // uses depends on the systems the scene callback renders, which no
        // declaration input describes.
        builder.DeclareDraw(targets, oit ? s_Data.ParticleShaderOIT : s_Data.ParticleShader);
        builder.DeclareDraw(targets, oit ? s_Data.MeshParticleShaderOIT : s_Data.MeshParticleShader);
        builder.DeclareDraw(targets, oit ? s_Data.TrailShaderOIT : s_Data.TrailShader);
        builder.DeclareDraw(targets, oit ? s_Data.GPUBillboardShaderOIT : s_Data.GPUBillboardShader);
    }

    bool ParticleBatchRenderer::IsOITMode()
    {
        return s_Data.UseOITShader;
    }

    void ParticleBatchRenderer::Flush()
    {
        if (s_Data.InstanceCount == 0)
        {
            return;
        }

        OLO_PROFILE_FUNCTION();

        // Upload instance data to GPU
        u32 dataSize = s_Data.InstanceCount * sizeof(ParticleInstance);
        s_Data.InstanceVBO->SetData({ s_Data.InstanceBase.get(), dataSize });

        // Populate ParticleParams UBO
        bool hasTexture = (s_Data.CurrentTexture && s_Data.CurrentTexture != s_Data.WhiteTexture);
        UploadParticleParams(hasTexture);

        // Bind shader (classic or OIT variant depending on active mode)
        if (const Ref<Shader>* activeShader =
                SelectParticleShader(s_Data.UseOITShader, s_Data.ParticleShader, s_Data.ParticleShaderOIT, "billboard particle"))
        {
            (*activeShader)->Bind();

            // Bind textures
            BindParticleTextures(hasTexture, hasTexture ? s_Data.CurrentTexture->GetRHIHandle() : RHI::NullResource);

            // Instanced draw call
            RenderCommand::DrawIndexedInstanced(s_Data.VAO, 6, s_Data.InstanceCount);

            ++s_Data.Stats.DrawCalls;
            s_Data.Stats.InstanceCount += s_Data.InstanceCount;
        }

        // Reset write cursor so Flush is self-contained even in code paths that
        // don't immediately call StartNewBatch (e.g. EndBatch).
        s_Data.InstanceCount = 0;
        s_Data.InstancePtr = s_Data.InstanceBase.get();
    }

    void ParticleBatchRenderer::RenderMeshParticles(const Ref<Mesh>& mesh,
                                                    std::span<const MeshParticleInstance> instances,
                                                    const Ref<Texture2D>& texture)
    {
        if (!mesh || !mesh->IsValid() || instances.empty())
        {
            return;
        }

        OLO_PROFILE_FUNCTION();

        // Populate ParticleParams UBO (reuse the same UBO at binding 2)
        const u32 itemCount = std::clamp(static_cast<u32>(instances.size() / 32), 1u, MAX_RENDER_WORKERS);
        while (s_Data.MeshRecordingUploads.size() < itemCount)
            s_Data.MeshRecordingUploads.push_back(UniformBuffer::Create(sizeof(MeshParticleInstance), ShaderBindingLayout::UBO_PARTICLE_MESH_INSTANCE));
        bool hasTexture = (texture != nullptr);
        UploadParticleParams(hasTexture);

        // Re-bind mesh instance UBO (ScenePass CommandDispatch may overwrite binding 3)
        s_Data.MeshInstanceUBO->Bind();

        // Bind mesh shader
        const Ref<Shader>* meshShader = SelectParticleShader(s_Data.UseOITShader, s_Data.MeshParticleShader,
                                                             s_Data.MeshParticleShaderOIT, "mesh particle");
        if (!meshShader)
            return;
        (*meshShader)->Bind();

        // Bind textures
        BindParticleTextures(hasTexture, hasTexture ? texture->GetRHIHandle() : RHI::NullResource);

        auto vao = mesh->GetVertexArray();
        u32 indexCount = mesh->GetIndexCount();

        // Render each mesh particle individually (one draw call per particle).
        // The shader cross-compilation pipeline now handles gl_InstanceIndex
        // correctly (OpenGLShader.cpp rewrites the cross-compiled GLSL before
        // the OpenGL shaderc pass; see Particle_Billboard_GPU.glsl for a
        // working example). Migrating this mesh-particle path to a real
        // DrawMeshInstanced + ModelInstanceBuffer upload is a future
        // optimisation — see GPU instancing (#173).
        RenderCommand::RecordParallel(itemCount, [&](u32 itemIndex)
                                      {
            auto& upload = s_Data.MeshRecordingUploads[itemIndex];
            const sizet end = instances.size() * (itemIndex + 1) / itemCount;
            for (sizet i = instances.size() * itemIndex / itemCount; i < end; ++i)
            {
                upload->SetData(&instances[i], sizeof(MeshParticleInstance));
                upload->Bind();
                RenderCommand::DrawIndexed(vao, indexCount);
            } });
        s_Data.Stats.DrawCalls += static_cast<u32>(instances.size());
        s_Data.Stats.InstanceCount += static_cast<u32>(instances.size());
    }

    void ParticleBatchRenderer::SubmitTrailQuad(std::span<const glm::vec3, 4> positions,
                                                std::span<const glm::vec4, 4> colors,
                                                std::span<const glm::vec2, 4> texCoords,
                                                int entityID)
    {
        if (s_Data.TrailQuadCount >= ParticleBatchData::MaxTrailQuads)
        {
            FlushTrails();
            s_Data.TrailQuadCount = 0;
            s_Data.TrailVertexPtr = s_Data.TrailVertexBase.get();
        }

        for (u32 i = 0; i < 4; ++i)
        {
            s_Data.TrailVertexPtr->Position = positions[i];
            s_Data.TrailVertexPtr->Color = colors[i];
            s_Data.TrailVertexPtr->TexCoord = texCoords[i];
            s_Data.TrailVertexPtr->EntityID = entityID;
            ++s_Data.TrailVertexPtr;
        }

        ++s_Data.TrailQuadCount;
    }

    void ParticleBatchRenderer::SetTrailTexture(const Ref<Texture2D>& texture)
    {
        const auto& newTex = texture ? texture : s_Data.WhiteTexture;

        if (s_Data.CurrentTrailTexture && s_Data.CurrentTrailTexture != newTex && s_Data.TrailQuadCount > 0)
        {
            FlushTrails();
            s_Data.TrailQuadCount = 0;
            s_Data.TrailVertexPtr = s_Data.TrailVertexBase.get();
        }

        s_Data.CurrentTrailTexture = newTex;
    }

    void ParticleBatchRenderer::FlushTrails()
    {
        if (s_Data.TrailQuadCount == 0)
        {
            return;
        }

        OLO_PROFILE_FUNCTION();

        // Upload trail vertex data
        u32 dataSize = static_cast<u32>(reinterpret_cast<u8*>(s_Data.TrailVertexPtr) - reinterpret_cast<u8*>(s_Data.TrailVertexBase.get()));
        s_Data.TrailVBO->SetData({ s_Data.TrailVertexBase.get(), dataSize });

        // Populate ParticleParams UBO
        bool hasTexture = (s_Data.CurrentTrailTexture && s_Data.CurrentTrailTexture != s_Data.WhiteTexture);
        UploadParticleParams(hasTexture);

        // Bind trail shader
        if (const Ref<Shader>* trailShader =
                SelectParticleShader(s_Data.UseOITShader, s_Data.TrailShader, s_Data.TrailShaderOIT, "particle trail"))
        {
            (*trailShader)->Bind();

            // Bind textures
            BindParticleTextures(hasTexture, hasTexture ? s_Data.CurrentTrailTexture->GetRHIHandle() : RHI::NullResource);

            // Draw trail quads
            u32 indexCount = s_Data.TrailQuadCount * 6;
            RenderCommand::DrawIndexed(s_Data.TrailVAO, indexCount);

            ++s_Data.Stats.DrawCalls;
            s_Data.Stats.InstanceCount += s_Data.TrailQuadCount;
        }
    }

    void ParticleBatchRenderer::RenderGPUBillboards(GPUParticleSystem& gpuSystem,
                                                    const Ref<Texture2D>& texture,
                                                    const f32 streakSeconds)
    {
        OLO_PROFILE_FUNCTION();

        if (!gpuSystem.IsInitialized())
        {
            return;
        }

        // Populate ParticleParams UBO
        bool hasTexture = (texture != nullptr);
        UploadParticleParams(hasTexture, streakSeconds);

        // Bind GPU billboard shader -- the OIT variant inside the OIT pass, the
        // same choice every particle draw makes.
        const Ref<Shader>* shader = SelectParticleShader(s_Data.UseOITShader, s_Data.GPUBillboardShader,
                                                         s_Data.GPUBillboardShaderOIT, "GPU billboard particle");
        if (!shader)
            return;
        (*shader)->Bind();

        // Bind particle and alive-index SSBOs so the vertex shader can read them
        gpuSystem.GetParticleSSBO()->Bind();
        gpuSystem.GetAliveIndexSSBO()->Bind();
        // Previous-frame positions (binding 14) for per-particle motion vectors
        gpuSystem.GetPrevPositionSSBO()->Bind();

        // Bind textures
        BindParticleTextures(hasTexture, hasTexture ? texture->GetRHIHandle() : RHI::NullResource);

        // Indirect draw using the GPU-dedicated VAO (no instance attributes)
        RenderCommand::DrawElementsIndirect(s_Data.GPUVAO, gpuSystem.GetIndirectDrawSSBO()->GetRHIHandle());

        ++s_Data.Stats.DrawCalls;
        // InstanceCount not updated here: GetAliveCount() requires a GPU→CPU readback that would stall the pipeline
    }

    void ParticleBatchRenderer::StartNewBatch()
    {
        s_Data.InstanceCount = 0;
        s_Data.InstancePtr = s_Data.InstanceBase.get();
    }

    void ParticleBatchRenderer::ResetStats()
    {
        s_Data.Stats = {};
    }

    ParticleBatchRenderer::Statistics ParticleBatchRenderer::GetStats()
    {
        return s_Data.Stats;
    }
} // namespace OloEngine
