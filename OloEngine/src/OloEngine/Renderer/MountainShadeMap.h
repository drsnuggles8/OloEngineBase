#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/MountainShadeQuality.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"

#include <glm/glm.hpp>
#include <array>

namespace OloEngine
{
    // A square field of world heights that casts, shared with the worker that reads it.
    struct MountainHeights : RefCounted
    {
        TArray<f32> Metres;
        u32 Posts = 0;
        f32 ExtentMetres = 0.0f;
    };

    // The ground whose ridges cast on each other: a terrain, and the wider ground
    // around it if there is one.
    struct MountainGround
    {
        Ref<MountainHeights> Near;
        Ref<MountainHeights> Wide; // may be null
        glm::vec2 Centre{ 0.0f };  // absolute world x and z of both fields' middle
    };

    // Shadows between mountains (issue #2173). The shadow maps end a kilometre or two
    // from the eye; this carries the shade of every ridge at every distance.
    //
    // One RG16F texture holds how high the shade reaches over each place
    // (TerrainSunVisibility), for the terrain and for the ground around it, at up to
    // three positions of the sun: two that the picture fades between as the sun moves,
    // and one that a worker's next result is copied into, a strip a frame. Whatever
    // stands above the ground (trees, buildings, lift towers, skiers) reads the same
    // texture with its own height.
    //
    // Consumed by include/AtmosphereShading.glsl, so every lit path has it: slot
    // TEX_MOUNTAIN_SHADE, transforms in AtmosphereShadingUBO. Render thread only.
    class MountainShadeMap
    {
      public:
        // The sun moves this far before the shade is worked out again: a little more
        // than half its own width, so a step is never seen.
        static constexpr f32 kStepRadians = 0.006f;
        // A jump of this much (a new hour) is shown at once, without a fade. With another ground
        // too (a loaded game), or after a scene without one (the menu), Update waits for it.
        static constexpr f32 kJumpRadians = 0.05f;
        static constexpr f32 kLongestFadeSeconds = 4.0f;

        // The three vec4 lanes of AtmosphereShadingUBO. All zero switches the shade off.
        struct Lanes
        {
            glm::vec4 Params{ 0.0f }; // x = enabled, y = share of the newer state, z = its slot, w = the older's slot
            glm::vec4 Near{ 0.0f };   // xy = middle (render-relative x, z), z = 1 / extent, w = half a texel
            glm::vec4 Wide{ 0.0f };   // same; z = 0 without ground around the terrain
            glm::vec4 Height{ 0.0f }; // x = what a stored 0 stands for (render-relative y)
        };

        // The ground that casts from now on. The scene calls this every frame; only a
        // change costs anything. Default-constructed for a scene without one: what is there
        // is then kept but not shown, because another scene may draw in between.
        static void SetGround(const MountainGround& ground);
        static void SetQuality(MountainShadeQuality quality);
        [[nodiscard]] static MountainShadeQuality GetQuality();

        // Once a frame, before the block is filled. `towardLight` is the direction to the
        // sun or the moon, whichever lights the scene.
        static void Update(const glm::vec3& towardLight, f32 deltaSeconds);
        // Wait for the worker and show its result whole: a capture must not depend on how
        // fast the machine is.
        static void Finish(const glm::vec3& towardLight);

        [[nodiscard]] static Lanes GetLanes(const glm::vec3& renderOrigin);
        [[nodiscard]] static RHI::ResourceHandle GetTextureHandle();
        // For a pass that runs after something else has used the slot.
        static void BindForShading();

        // Free the texture and the heights, and wait for the worker; the quality stays. Safe to
        // call twice. Renderer3D::ResetSceneState calls it too: the next world starts without this one's ridges.
        static void Shutdown();
        // Whether anything of a world is held (Renderer3D::HoldsWorldCache).
        [[nodiscard]] static bool HoldsWorldCache();
    };
} // namespace OloEngine
