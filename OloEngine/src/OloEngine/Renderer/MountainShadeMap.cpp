#include "OloEnginePCH.h"
#include "OloEngine/Renderer/MountainShadeMap.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Task/Task.h"
#include "OloEngine/Terrain/TerrainSunVisibility.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace OloEngine
{
    namespace
    {
        constexpr u32 kSlots = 3;
        constexpr u32 kStripsPerState = 8;

        // One position of the sun, worked out: the terrain's texels, then the wider
        // ground's, each row of the texture whole.
        struct ShadeState : RefCounted
        {
            glm::vec3 TowardLight{ 0.0f };
            u32 Side = 0;
            TArray<f32> Texels; // ceilings minus Reference: 2 values, 2 * Side texels, Side rows
        };

        struct Data
        {
            MountainGround Ground;
            MountainShadeQuality Quality = MountainShadeQuality::High;
            f32 Reference = 0.0f; // near the middle of the heights, where a half float is finest

            Ref<Texture2D> Texture;
            u32 Side = 0; // of the texture

            Ref<ShadeState> Job;
            std::optional<Tasks::TTask<bool>> Task;
            Ref<ShadeState> Copying; // finished, on its way into the texture
            u32 Strip = 0;

            u32 Newer = 0;
            u32 Older = 0;
            glm::vec3 NewerLight{ 0.0f };
            f32 Fade = 1.0f;
            f32 FadeSeconds = 0.0f;
            f32 SinceNewer = 0.0f;
            bool Shown = false;   // the scene being drawn has such a ground
            bool Resumed = false; // and the last one had not
            bool Ready = false;
            bool Stale = false; // the ground changed since the last state was asked for
            bool Failed = false;
        };

        Data s_Data;

        [[nodiscard]] u32 SideOf(MountainShadeQuality quality)
        {
            return quality == MountainShadeQuality::High ? 1024u : 512u;
        }

        [[nodiscard]] bool SamePlace(const MountainGround& a, const MountainGround& b)
        {
            const auto sameExtent = [](const Ref<MountainHeights>& left, const Ref<MountainHeights>& right)
            { return static_cast<bool>(left) == static_cast<bool>(right) &&
                     (!left || Math::BitwiseEqual(left->ExtentMetres, right->ExtentMetres)); };
            return Math::BitwiseEqual(a.Centre, b.Centre) && sameExtent(a.Near, b.Near) && sameExtent(a.Wide, b.Wide);
        }

        [[nodiscard]] f32 AngleBetween(const glm::vec3& a, const glm::vec3& b)
        {
            return std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b));
        }

        [[nodiscard]] bool Work(Ref<ShadeState> state, const MountainGround& ground, f32 reference)
        {
            const auto view = [](const Ref<MountainHeights>& heights)
            {
                return heights ? TerrainSunVisibility::Ground{ { heights->Metres.GetData(), static_cast<sizet>(heights->Metres.Num()) },
                                                               heights->Posts,
                                                               heights->ExtentMetres }
                               : TerrainSunVisibility::Ground{};
            };
            const auto shade = TerrainSunVisibility::Compute(view(ground.Near), view(ground.Wide), state->TowardLight);
            const u32 side = state->Side;
            state->Texels.Init(TerrainSunVisibility::kNoCeiling, static_cast<i32>(side * side * 4));
            for (u32 half = 0; half < 2; ++half)
            {
                const auto ceilings = shade.Resample(half == 1, side);
                if (ceilings.IsEmpty())
                    continue;
                for (u32 z = 0; z < side; ++z)
                {
                    for (u32 x = 0; x < side; ++x)
                    {
                        const glm::vec2 value = ceilings[static_cast<i32>(z * side + x)] - reference;
                        const i32 to = static_cast<i32>((z * side * 2 + half * side + x) * 2);
                        state->Texels[to] = value.x;
                        state->Texels[to + 1] = value.y;
                    }
                }
            }
            return true;
        }

        void Launch(const glm::vec3& towardLight)
        {
            auto state = Ref<ShadeState>::Create();
            state->TowardLight = towardLight;
            state->Side = SideOf(s_Data.Quality);
            s_Data.Job = state;
            s_Data.Stale = false;
            // The heights are shared, never copied: whoever changes them makes new ones.
            s_Data.Task = Tasks::Launch("MountainShade", [state, ground = s_Data.Ground, reference = s_Data.Reference]
                                        { return Work(state, ground, reference); }, Tasks::ETaskPriority::BackgroundNormal);
        }

        void DropWork()
        {
            if (s_Data.Task)
                s_Data.Task->Wait();
            s_Data.Task.reset();
            s_Data.Job = nullptr;
            s_Data.Copying = nullptr;
            s_Data.Strip = 0;
        }

        void ReleaseTexture()
        {
            if (s_Data.Texture)
            {
                CommandDispatch::InvalidateTextureBinding(s_Data.Texture->GetRHIHandle());
                CommandDispatch::SetMountainShadeTexture({});
            }
            s_Data.Texture = nullptr;
            s_Data.Side = 0;
            s_Data.Ready = false;
        }

        [[nodiscard]] bool EnsureTexture(u32 side)
        {
            if (s_Data.Texture && s_Data.Side == side)
                return true;
            ReleaseTexture();
            TextureSpecification spec;
            spec.Width = side * 2;
            spec.Height = side * kSlots;
            spec.Format = ImageFormat::RG16F;
            spec.GenerateMips = false;
            s_Data.Texture = Texture2D::Create(spec);
            if (!s_Data.Texture || !s_Data.Texture->GetRHIHandle().IsValid())
            {
                OLO_CORE_ERROR("MountainShadeMap: no texture of {}x{}; the mountains cast no shade", spec.Width, spec.Height);
                s_Data.Texture = nullptr;
                s_Data.Failed = true;
                return false;
            }
            RenderCommand::SetTextureWrap(s_Data.Texture->GetRHIHandle(), RHI::AddressMode::ClampToEdge);
            s_Data.Side = side;
            return true;
        }

        // Copy the next strip of the finished state into the slot nobody reads. True once it is whole.
        [[nodiscard]] bool CopyStrip(u32 strips)
        {
            const u32 side = s_Data.Copying->Side;
            const u32 rows = side / kStripsPerState;
            const u32 from = s_Data.Strip * rows;
            const u32 count = std::min(strips * rows, side - from);
            // Three slots, at most two of them read: one is always free.
            u32 target = 0;
            while (target == s_Data.Newer || target == s_Data.Older)
                ++target;
            s_Data.Texture->SubImage(0, target * side + from, side * 2, count, s_Data.Copying->Texels.GetData() + static_cast<sizet>(from) * side * 4,
                                     static_cast<u32>(static_cast<sizet>(count) * side * 4 * sizeof(f32)));
            s_Data.Strip += strips;
            if (s_Data.Strip < kStripsPerState)
                return false;

            const bool jump = !s_Data.Ready || AngleBetween(s_Data.NewerLight, s_Data.Copying->TowardLight) > MountainShadeMap::kJumpRadians;
            s_Data.Older = jump ? target : s_Data.Newer;
            s_Data.Newer = target;
            s_Data.NewerLight = s_Data.Copying->TowardLight;
            // Fade for as long as the last state was shown: a steady sun then never stops.
            s_Data.FadeSeconds = std::min(s_Data.SinceNewer, MountainShadeMap::kLongestFadeSeconds);
            s_Data.SinceNewer = 0.0f;
            s_Data.Fade = jump ? 1.0f : 0.0f;
            s_Data.Ready = true;
            s_Data.Copying = nullptr;
            s_Data.Strip = 0;
            return true;
        }

        void Collect()
        {
            (void)s_Data.Task->GetResult();
            s_Data.Task.reset();
            s_Data.Copying = std::move(s_Data.Job);
            s_Data.Job = nullptr;
            s_Data.Strip = 0;
        }
    } // namespace

    void MountainShadeMap::SetGround(const MountainGround& ground)
    {
        const bool wasShown = s_Data.Shown;
        s_Data.Shown = static_cast<bool>(ground.Near);
        if (!s_Data.Shown)
            return;
        s_Data.Resumed = s_Data.Resumed || !wasShown;
        const bool samePlace = SamePlace(s_Data.Ground, ground);
        if (samePlace && s_Data.Ground.Near.Raw() == ground.Near.Raw() && s_Data.Ground.Wide.Raw() == ground.Wide.Raw())
            return;
        // Graded ground: the old shade stays until the new one is there. A worker still busy
        // holds the heights it started with.
        s_Data.Stale = true;
        if (!samePlace)
        {
            DropWork();
            s_Data.Ready = false;
            s_Data.Failed = false;
            f32 low = std::numeric_limits<f32>::max();
            f32 high = std::numeric_limits<f32>::lowest();
            for (const auto& heights : { ground.Near, ground.Wide })
            {
                if (!heights)
                    continue;
                for (const f32 metres : heights->Metres)
                {
                    low = std::min(low, metres);
                    high = std::max(high, metres);
                }
            }
            s_Data.Reference = low <= high ? 0.5f * (low + high) : 0.0f;
        }
        s_Data.Ground = ground;
    }

    void MountainShadeMap::SetQuality(MountainShadeQuality quality)
    {
        if (s_Data.Quality == quality)
            return;
        DropWork();
        ReleaseTexture();
        s_Data.Quality = quality;
        s_Data.Failed = false;
    }

    MountainShadeQuality MountainShadeMap::GetQuality()
    {
        return s_Data.Quality;
    }

    void MountainShadeMap::Update(const glm::vec3& towardLight, f32 deltaSeconds)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.Shown || s_Data.Quality == MountainShadeQuality::Off || s_Data.Failed)
            return;
        const f32 length = glm::length(towardLight);
        if (!std::isfinite(length) || length < 1.0e-6f)
            return;
        const glm::vec3 light = towardLight / length;
        const f32 elapsed = std::isfinite(deltaSeconds) ? std::max(deltaSeconds, 0.0f) : 0.0f;
        s_Data.SinceNewer += elapsed;
        s_Data.Fade = s_Data.FadeSeconds > 0.0f ? std::min(s_Data.Fade + elapsed / s_Data.FadeSeconds, 1.0f) : 1.0f;

        // The first state is worth waiting for: without it a valley in the shade starts lit. So is
        // the first after a menu or a load, which would start with the shade of the game before.
        const f32 away = s_Data.Ready ? AngleBetween(s_Data.NewerLight, light) : 0.0f;
        const bool jumped = away > kJumpRadians;
        const bool otherGame = (s_Data.Stale && jumped) || (s_Data.Resumed && (s_Data.Stale || jumped));
        s_Data.Resumed = false;
        if (!s_Data.Ready || otherGame)
        {
            Finish(light);
            return;
        }
        if (s_Data.Task && s_Data.Task->IsCompleted())
            Collect();
        // The slot a new state goes into is only free once the older one has faded out.
        if (s_Data.Copying && (s_Data.Fade >= 1.0f || away > kJumpRadians) && EnsureTexture(s_Data.Copying->Side))
        {
            (void)CopyStrip(away > kJumpRadians ? kStripsPerState : 1u);
            return;
        }
        if (!s_Data.Task && !s_Data.Copying && (away > kStepRadians || s_Data.Stale))
            Launch(light);
    }

    void MountainShadeMap::Finish(const glm::vec3& towardLight)
    {
        OLO_PROFILE_FUNCTION();

        const f32 length = glm::length(towardLight);
        if (!s_Data.Shown || s_Data.Quality == MountainShadeQuality::Off || s_Data.Failed || !std::isfinite(length) || length < 1.0e-6f)
            return;
        DropWork();
        Launch(towardLight / length);
        s_Data.Task->Wait();
        Collect();
        if (!EnsureTexture(s_Data.Copying->Side))
        {
            DropWork();
            return;
        }
        s_Data.Ready = false; // no fade from whatever was there
        (void)CopyStrip(kStripsPerState);
    }

    MountainShadeMap::Lanes MountainShadeMap::GetLanes(const glm::vec3& renderOrigin)
    {
        Lanes lanes;
        if (!s_Data.Shown || !s_Data.Ready || !s_Data.Texture || s_Data.Quality == MountainShadeQuality::Off)
            return lanes;
        const glm::vec2 middle = s_Data.Ground.Centre - glm::vec2(renderOrigin.x, renderOrigin.z);
        const f32 halfTexel = 0.5f / static_cast<f32>(s_Data.Side);
        lanes.Params = glm::vec4(1.0f, s_Data.Fade, static_cast<f32>(s_Data.Newer), static_cast<f32>(s_Data.Older));
        lanes.Near = glm::vec4(middle, 1.0f / s_Data.Ground.Near->ExtentMetres, halfTexel);
        if (s_Data.Ground.Wide)
            lanes.Wide = glm::vec4(middle, 1.0f / s_Data.Ground.Wide->ExtentMetres, halfTexel);
        lanes.Height = glm::vec4(s_Data.Reference - renderOrigin.y, 0.0f, 0.0f, 0.0f);
        return lanes;
    }

    RHI::ResourceHandle MountainShadeMap::GetTextureHandle()
    {
        return s_Data.Ready && s_Data.Texture ? s_Data.Texture->GetRHIHandle() : RHI::NullResource;
    }

    void MountainShadeMap::BindForShading()
    {
        if (const auto texture = GetTextureHandle(); texture.IsValid())
            HeapBinding::PublishTextureOffsetAndBind(ShaderBindingLayout::TEX_MOUNTAIN_SHADE, texture, RHI::HeapSlotLifetime::Persistent);
    }

    void MountainShadeMap::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        DropWork();
        ReleaseTexture();
        const auto quality = s_Data.Quality;
        s_Data = Data{};
        s_Data.Quality = quality;
    }

    bool MountainShadeMap::HoldsWorldCache()
    {
        return s_Data.Ground.Near || s_Data.Ground.Wide || s_Data.Texture || s_Data.Task || s_Data.Job || s_Data.Copying;
    }
} // namespace OloEngine
