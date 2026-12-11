#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/ReflectionProbeDistanceField.h"
#include "OloEngine/Renderer/RendererResource.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Mesh.h"

namespace OloEngine
{
    // Forward declaration
    class ShaderLibrary;
    class RefCounted;

    enum class IBLQuality
    {
        Low = 0,    // Fast generation, lower quality
        Medium = 1, // Balanced quality/performance
        High = 2,   // High quality, slower generation
        Ultra = 3   // Maximum quality, longest generation time
    };

    struct IBLConfiguration
    {
        // Quality settings
        IBLQuality Quality = IBLQuality::Medium;
        bool UseImportanceSampling = true;
        bool UseSphericalHarmonics = false; // Alternative to irradiance cubemap

        // Resolution settings
        u32 IrradianceResolution = 32; // Diffuse irradiance map resolution
        u32 PrefilterResolution = 128; // Specular prefilter map resolution
        u32 BRDFLutResolution = 512;   // BRDF lookup table resolution

        // Sample counts for Monte Carlo integration
        u32 IrradianceSamples = 1024; // Samples for irradiance generation
        u32 PrefilterSamples = 1024;  // Samples for prefilter generation

        // NOTE: there is deliberately no multithreading/parallel-bake knob here.
        // The engine renders on a single OpenGL 4.6 context, so the six cubemap
        // faces cannot be submitted from multiple threads. A former
        // EnableMultithreading flag promised exactly that and was a permanent
        // no-op; it was removed. See IBLPrecompute::RenderToCubemap for the
        // single-context bake rationale.

        // Disk-cache control. The IBL disk cache is keyed on the source
        // cubemap's path + this config, and the cache header additionally
        // stores the source file's last-write-time, so an in-place edit of a
        // file-backed .hdr/.png is detected and re-baked (IBLCache::TryLoad
        // rejects a stale entry). That timestamp check only works for real
        // files, though: procedurally generated cubemaps whose pixels change at
        // runtime keep a constant debug path ("Generated Cubemap") with no
        // mtime, so they must still set this false so a stale cache entry can't
        // be served for freshly-baked content (e.g. ProceduralSky changing sun
        // direction / turbidity / exposure).
        bool UseDiskCache = true;

        // A bake repeated while frames run (a time-of-day sky's keyframes,
        // issue #1993): no GPU wait to time the irradiance bake and no info
        // lines per bake. One-off bakes keep both.
        bool Recurring = false;

        // A BRDF table to use instead of integrating a new one. The table
        // depends only on BRDFLutResolution and the sample settings, so a
        // caller baking repeatedly with one configuration hands the first
        // bake's table to the rest. Ignored when its size does not match.
        Ref<Texture2D> SharedBRDFLut;
    };

    struct EnvironmentMapSpecification
    {
        FString FilePath;
        u32 Resolution = 512;
        ImageFormat Format = ImageFormat::RGBA32F;
        bool GenerateIBL = true;
        bool GenerateMipmaps = true;
        IBLConfiguration IBLConfig; // Enhanced IBL configuration
    };

    class EnvironmentMap : public RendererResource
    {
      public:
        EnvironmentMap(const EnvironmentMapSpecification& spec);

        // Defined out of line. The environment map books nothing with the
        // RendererMemoryTracker itself (#1342): its cubemap and IBL textures book their own
        // bytes, and an aggregate booking on `this` counted them twice.
        ~EnvironmentMap();

        // Initialize IBL system with shader library (call once at engine startup)
        static void InitializeIBLSystem(ShaderLibrary& shaderLibrary);

        // Load environment map from HDR file
        static Ref<EnvironmentMap> Create(const EnvironmentMapSpecification& spec);
        static Ref<EnvironmentMap> CreateFromCubemap(const Ref<TextureCubemap>& cubemap);
        static Ref<EnvironmentMap> CreateFromCubemap(const Ref<TextureCubemap>& cubemap, const IBLConfiguration& iblConfig);
        // An environment over textures made elsewhere, generating nothing: the
        // time-of-day sky presents its live cubemap and its blended IBL maps
        // through one (issue #1993).
        static Ref<EnvironmentMap> CreateFromTextures(const Ref<TextureCubemap>& environment,
                                                      const Ref<TextureCubemap>& irradiance,
                                                      const Ref<TextureCubemap>& prefilter,
                                                      const Ref<Texture2D>& brdfLut);
        static Ref<EnvironmentMap> CreateFromEquirectangular(const std::string& filePath);
        static Ref<EnvironmentMap> CreateFromEquirectangular(const std::string& filePath, const IBLConfiguration& iblConfig);

        // Get textures
        const Ref<TextureCubemap>& GetEnvironmentMap() const
        {
            return m_EnvironmentMap;
        }
        const Ref<TextureCubemap>& GetIrradianceMap() const
        {
            return m_IrradianceMap;
        }
        const Ref<TextureCubemap>& GetPrefilterMap() const
        {
            return m_PrefilterMap;
        }
        const Ref<Texture2D>& GetBRDFLutMap() const
        {
            return m_BRDFLutMap;
        }

        // Check if IBL is available
        bool HasIBL() const
        {
            return m_IrradianceMap && m_PrefilterMap && m_BRDFLutMap;
        }

        // Radial-distance field captured alongside a reflection-probe bake
        // (issue #705). Null for every non-probe environment (skies, HDR
        // files) — deliberately NOT part of HasIBL(), which gates plain
        // IBL consumers that have no use for distance.
        void SetProbeDistanceField(const Ref<ReflectionProbeDistanceField>& field)
        {
            m_ProbeDistanceField = field;
        }
        const Ref<ReflectionProbeDistanceField>& GetProbeDistanceField() const
        {
            return m_ProbeDistanceField;
        }
        bool HasProbeDistanceField() const
        {
            return m_ProbeDistanceField != nullptr;
        }

        // Get specification
        const EnvironmentMapSpecification& GetSpecification() const
        {
            return m_Specification;
        }

        // Enhanced IBL configuration
        void SetIBLConfiguration(const IBLConfiguration& config);
        const IBLConfiguration& GetIBLConfiguration() const
        {
            return m_Specification.IBLConfig;
        }

        // Generate IBL with custom settings
        void RegenerateIBL(const IBLConfiguration& config);

      private:
        void GenerateIBLTextures();

        // Enhanced IBL generation with configurable quality
        void GenerateIBLWithConfig(const IBLConfiguration& config);
        void GenerateIrradianceMapWithConfig(const IBLConfiguration& config);
        void GeneratePrefilterMapWithConfig(const IBLConfiguration& config);
        void GenerateBRDFLutWithConfig(const IBLConfiguration& config);

        Ref<TextureCubemap> ConvertEquirectangularToCubemap(const std::string& filePath);

      public:
        // Asset interface — must be public so AssetManager::GetAsset<EnvironmentMap>() /
        // GetAllAssetsWithType<T>() can read the static type tag.
        static AssetType GetStaticType()
        {
            return AssetType::EnvMap;
        }
        AssetType GetAssetType() const override
        {
            return GetStaticType();
        }

      private:
        EnvironmentMapSpecification m_Specification;
        Ref<TextureCubemap> m_EnvironmentMap;
        Ref<TextureCubemap> m_IrradianceMap;
        Ref<TextureCubemap> m_PrefilterMap;
        Ref<Texture2D> m_BRDFLutMap;
        Ref<ReflectionProbeDistanceField> m_ProbeDistanceField; // probe bakes only (issue #705)

        // Static shader library for IBL operations
        static ShaderLibrary* s_ShaderLibrary;
    };
} // namespace OloEngine
