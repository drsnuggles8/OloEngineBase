#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Wind/WindField.h"
#include <glm/glm.hpp>

namespace OloEngine
{
    class ComputeShader;
    class Texture3D;
    class UniformBuffer;

    /**
     * @brief The renderer's copy of the frame's wind (docs/guides/wind-field.md).
     *
     * Update() publishes one snapshot per frame: direction, speed, gusts and
     * the instant they are evaluated at, all from the scene (WindField). Every
     * GPU reader evaluates the same gust formula from it (WindField.glsl):
     *   - foliage, through its own UBO (ApplyFoliageWind)
     *   - GPU particles, snow included, through WindUBO (WindSampling.glsl)
     *
     * Particles add turbulence from a camera-centred RGBA16F volume. It is
     * generated on demand, by the first PrepareTurbulence() after an Update():
     * a frame without a wind-driven particle dispatches no wind work at all.
     */
    class WindSystem
    {
      public:
        /// Initialize GPU resources (compute shader, 3D texture, UBO).
        static void Init();

        /// Release GPU resources.
        static void Shutdown();

        /// @return true after Init() succeeds.
        [[nodiscard]] static bool IsInitialized();

        /**
         * @brief Publish this frame's wind.
         *
         * Uploads WindUBOData and marks the turbulence volume out of date. The
         * clock is the caller's: the scene's animation clock, the one foliage
         * and Scene::GetWindField() use.
         *
         * @param settings   Current scene-level wind parameters.
         * @param cameraPos  Camera world position (grid is re-centered here).
         * @param time       The instant this frame shows, seconds.
         * @param prevTime   The instant the previous frame showed.
         */
        static void Update(const WindSettings& settings, const glm::vec3& cameraPos, f32 time, f32 prevTime);

        /// Generate the turbulence volume if this frame's is still missing and
        /// bind it. GPUParticleSystem::Simulate calls it for a wind-driven
        /// system; call it before any other pass that includes WindSampling.glsl.
        static void PrepareTurbulence();

        /// How often the volume was generated since Init.
        [[nodiscard]] static u64 GetTurbulenceGenerations()
        {
            return s_Data.m_TurbulenceGenerations;
        }

        /// Bind the turbulence volume to TEX_WIND_FIELD (slot 29).
        static void BindWindTexture();

        // Forget the last published instant. The clock itself is the scene's,
        // which publishes its own on the next Update.
        static void ResetClock()
        {
            s_Data.m_Time = 0.0f;
        }
        [[nodiscard]] static f32 GetTime()
        {
            return s_Data.m_Time;
        }

        [[nodiscard]] static bool HasStableParameters()
        {
            return !s_Data.m_Initialized || s_Data.m_FoliageHistoryValid;
        }

        [[nodiscard]] static WindUBOData GetGPUData()
        {
            return s_Data.m_Initialized ? s_Data.m_GPUData : WindUBOData{};
        }

        /**
         * @brief The gusting wind at a point, for a caller with its own clock.
         *
         * WindField::VelocityAt, without the turbulence only GPU particles
         * add. Physics (sails, cloth) passes the deterministic
         * Scene::GetSimulationTime(); anything drawn beside the trees reads
         * Scene::GetWindField() instead, which is on their clock.
         *
         * @param settings  Current wind parameters.
         * @param worldPos  Query position, scene world space.
         * @param time      The caller's instant, seconds.
         */
        [[nodiscard]] static glm::vec3 GetWindAtPoint(const WindSettings& settings,
                                                      const glm::vec3& worldPos,
                                                      f32 time);

      private:
        struct WindSystemData
        {
            Ref<ComputeShader> m_GenerateShader;
            Ref<Texture3D> m_WindField;   // turbulence, 128³ RGBA16F
            Ref<UniformBuffer> m_WindUBO; // binding 15
            // Wind_Generate.comp's former bare uniforms (issue #691),
            // at UBO_WIND_GENERATE. Distinct from m_WindUBO above: that one is
            // what every wind CONSUMER reads; this is the generator's own
            // grid/turbulence description. C++ twin:
            // UBOStructures::WindGenerateUBO.
            Ref<UniformBuffer> m_GenerateUBO;
            WindUBOData m_GPUData;
            bool m_FoliageHistoryValid = false;
            bool m_HasPreviousUpdate = false;

            bool m_TurbulenceStale = false; // this frame's volume is still to be generated
            u64 m_TurbulenceGenerations = 0;

            f32 m_Time = 0.0f;
            bool m_Initialized = false;
        };

        static WindSystemData s_Data;
    };
} // namespace OloEngine
