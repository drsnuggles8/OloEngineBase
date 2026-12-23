#include "OloEnginePCH.h"
#include "OloEngine/Atmosphere/ClearAir.h"

#include "OloEngine/Debug/Instrumentor.h"
#include "OloEngine/Task/ParallelFor.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>

namespace OloEngine::ClearAir
{
    namespace
    {
        constexpr f32 kPi = glm::pi<f32>();
        constexpr f32 kDegToRad = glm::pi<f32>() / 180.0f;

        // Scattering and loss per kilometre at sea level, and the height over which
        // the matter thins to a third. Air and ozone: Bruneton 2008 / Hillaire 2020
        // for 680, 550 and 440 nm. Haze: Hillaire's for a haze of 1.
        constexpr glm::vec3 kAirScatter{ 5.802e-3f, 13.558e-3f, 33.1e-3f };
        constexpr glm::vec3 kOzoneLoss{ 0.650e-3f, 1.881e-3f, 0.085e-3f };
        constexpr f32 kHazeScatter = 3.996e-3f;
        constexpr f32 kHazeLoss = 4.44e-3f;
        constexpr f32 kAirThins = 8.0f;
        constexpr f32 kHazeThins = 1.2f;
        constexpr f32 kHazeForward = 0.8f; // g of the Cornette-Shanks phase function
        // Ozone lies in a layer from 10 to 40 km with its peak at 25.
        constexpr f32 kOzoneBottom = 10.0f;
        constexpr f32 kOzonePeak = 25.0f;
        constexpr f32 kOzoneTop = 40.0f;
        // The sun's colour above the air as a camera set to 5500 K sees it.
        constexpr glm::vec3 kSunColour{ 0.88f, 1.01f, 1.12f };

        constexpr f32 kHighestViewerKm = 12.0f;
        constexpr f32 kMostHaze = 256.0f;

        // The steps the slices are computed at. A mix between two neighbours is
        // within about 2 % of a table computed for the value itself while the sun is
        // up (docs/guides/clear-air-sky.md has the measurement).
        constexpr std::array kSunNodes = { -12.0f, -10.0f, -8.0f, -7.0f, -6.0f, -5.0f, -4.0f, -3.5f, -3.0f, -2.5f, -2.0f,
                                           -1.5f, -1.0f, -0.5f, 0.0f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f,
                                           6.0f, 8.0f, 10.0f, 12.0f, 15.0f, 18.0f, 22.0f, 26.0f, 30.0f, 35.0f, 40.0f,
                                           45.0f, 50.0f, 55.0f, 60.0f, 65.0f, 70.0f, 75.0f, 80.0f, 85.0f, 90.0f };
        constexpr std::array kHazeNodes = { 0.0f, 4.0f, 8.0f, 11.3f, 16.0f, 22.6f, 32.0f, 45.3f, 64.0f, 90.5f, 128.0f, 181.0f, kMostHaze };
        constexpr std::array kHeightNodes = { 0.0f, 0.1f, 0.25f, 0.5f, 1.0f, 1.5f, 2.0f, 2.5f, 3.0f, 3.5f, 4.0f, 5.0f, 6.0f, 8.0f, 10.0f, kHighestViewerKm };

        constexpr u32 kRaySteps = 32;
        constexpr u32 kGlowSteps = 20;
        constexpr u32 kGlowDirections = 64;
        constexpr u32 kGlowRows = 24;
        constexpr f32 kGlowLowestSun = -0.2f; // the sine of the sun's height at row 0; the last row is the zenith
        // More slices than one day needs between two steps of haze and of height.
        constexpr sizet kMostSlices = 256;

        struct Ray
        {
            f32 Length = 0.0f;
            bool MeetsGround = false;
        };

        // Until it meets the ground or leaves the air. Written with the height over
        // the ground: a distance from the earth's middle is good to half a metre only.
        [[nodiscard]] Ray TraceAir(f32 height, f32 up)
        {
            const f32 r = kGroundRadiusKm + height;
            const f32 rise = r * up;
            const f32 aboveGround = height * (2.0f * kGroundRadiusKm + height);
            if (const f32 inside = rise * rise - aboveGround; up < 0.0f && inside >= 0.0f)
                return { std::max(-rise - std::sqrt(inside), 0.0f), true };
            const f32 belowTop = (kAirTopKm - height) * (2.0f * kGroundRadiusKm + kAirTopKm + height);
            return { std::max(-rise + std::sqrt(std::max(rise * rise + belowTop, 0.0f)), 0.0f), false };
        }

        // Chapman's function: how many times the vertical column a slanted way out
        // holds. `x` is the distance from the earth's middle over the height in which
        // the matter thins to a third; the scaled error function in it is taken by
        // its rational bound.
        [[nodiscard]] f32 Slant(f32 x, f32 up)
        {
            const f32 z = up * std::sqrt(0.5f * x);
            return std::sqrt(2.0f * x) / (z + std::sqrt(z * z + 4.0f / kPi));
        }

        // How much matter a way out through the air passes, for a density of 1 at the sea.
        [[nodiscard]] f32 Column(f32 height, f32 up, f32 thins)
        {
            const f32 x = (kGroundRadiusKm + height) / thins;
            const f32 here = std::exp(-height / thins);
            if (up >= 0.0f)
                return thins * here * Slant(x, up);
            // Down to the lowest point of the way, and out from there on both sides.
            const f32 lowest = x * std::sqrt(std::max(1.0f - up * up, 0.0f));
            const f32 lowestHeight = std::max(lowest * thins - kGroundRadiusKm, 0.0f);
            return std::max(thins * (2.0f * std::exp(-lowestHeight / thins) * Slant(lowest, 0.0f) - here * Slant(x, -up)), 0.0f);
        }

        // The ozone over a height, and how much longer a slanted way through its layer is.
        [[nodiscard]] f32 OzoneAbove(f32 height)
        {
            constexpr f32 kHalf = kOzoneTop - kOzonePeak;
            if (height <= kOzoneBottom)
                return kHalf;
            if (height <= kOzonePeak)
                return kHalf - (height - kOzoneBottom) * (height - kOzoneBottom) / (2.0f * kHalf);
            const f32 left = std::max(kOzoneTop - height, 0.0f);
            return left * left / (2.0f * kHalf);
        }

        [[nodiscard]] f32 OzoneSlant(f32 height, f32 level)
        {
            const f32 share = level / (kGroundRadiusKm + std::max(kOzonePeak, height));
            return 1.0f / std::sqrt(std::max(1.0f - share * share, 2.0e-3f));
        }

        // The share of the light that gets from outside the air to a height, along a
        // way whose slope there is `up`. In closed form, because the sum along the
        // line of sight asks for it at every step.
        [[nodiscard]] glm::vec3 ShareArriving(f32 height, f32 up, f32 haze)
        {
            const f32 r = kGroundRadiusKm + height;
            const f32 rise = r * up;
            if (up < 0.0f && rise * rise - height * (2.0f * kGroundRadiusKm + height) >= 0.0f)
                return glm::vec3(0.0f);
            const f32 level = r * std::sqrt(std::max(1.0f - up * up, 0.0f));
            f32 ozone = OzoneAbove(height) * OzoneSlant(height, level);
            if (up < 0.0f)
            {
                const f32 lowest = level - kGroundRadiusKm;
                ozone = std::max(2.0f * OzoneAbove(std::max(lowest, 0.0f)) * OzoneSlant(lowest, level) - ozone, 0.0f);
            }
            return glm::exp(-(kAirScatter * Column(height, up, kAirThins) +
                              glm::vec3(kHazeLoss * haze * Column(height, up, kHazeThins)) + kOzoneLoss * ozone));
        }

        [[nodiscard]] f32 AirPhase(f32 cosAngle)
        {
            return 3.0f / (16.0f * kPi) * (1.0f + cosAngle * cosAngle);
        }

        [[nodiscard]] f32 HazePhase(f32 cosAngle)
        {
            constexpr f32 g = kHazeForward;
            const f32 spread = 1.0f + g * g - 2.0f * g * cosAngle;
            return 3.0f / (8.0f * kPi) * (1.0f - g * g) * (1.0f + cosAngle * cosAngle) / ((2.0f + g * g) * spread * std::sqrt(spread));
        }

        // What is scattered more than once, by the sine of the sun's height: one part
        // from the sky and one for a ground that throws all of its light back.
        struct GlowTable
        {
            std::array<glm::vec3, kGlowRows> Sky{};
            std::array<glm::vec3, kGlowRows> Ground{};
        };

        // The light along a line of sight, by what sent it to the eye. `Air` and
        // `Haze` still lack their phase functions; `Ground` is for a brightness of 1.
        struct Parts
        {
            glm::vec3 Air = glm::vec3(0.0f);
            glm::vec3 Haze = glm::vec3(0.0f);
            glm::vec3 Glow = glm::vec3(0.0f);
            glm::vec3 Ground = glm::vec3(0.0f);
        };

        struct Matter
        {
            glm::vec3 AirScatters;
            glm::vec3 Loses;
            f32 HazeScatters;
        };

        [[nodiscard]] Matter MatterAt(f32 height, f32 haze)
        {
            const glm::vec3 air = kAirScatter * std::exp(-height / kAirThins);
            const f32 low = haze * std::exp(-height / kHazeThins);
            const f32 ozone = std::max(1.0f - std::abs(height - kOzonePeak) / (kOzoneTop - kOzonePeak), 0.0f);
            return { air, air + glm::vec3(low * kHazeLoss) + kOzoneLoss * ozone, low * kHazeScatter };
        }

        [[nodiscard]] Parts March(f32 height, const glm::vec3& direction, const glm::vec3& towardSun, f32 haze, const GlowTable* glow, u32 steps)
        {
            Parts parts;
            const f32 r = kGroundRadiusKm + height;
            const Ray ray = TraceAir(height, direction.y);
            const f32 towardLight = glm::dot(direction, towardSun);
            const f32 aboveGround = height * (2.0f * kGroundRadiusKm + height);
            glm::vec3 through(1.0f);
            for (u32 i = 0; i < steps; ++i)
            {
                // Steps grow with the square of the way: the thick air near the eye gets the short ones.
                const f32 a = static_cast<f32>(i) / static_cast<f32>(steps);
                const f32 b = static_cast<f32>(i + 1) / static_cast<f32>(steps);
                const f32 way = 0.5f * (a * a + b * b) * ray.Length;
                const f32 step = (b * b - a * a) * ray.Length;
                const f32 over = aboveGround + way * way + 2.0f * r * direction.y * way;
                const f32 distance = std::sqrt(std::max(kGroundRadiusKm * kGroundRadiusKm + over, 1.0f));
                const f32 here = std::max(over / (distance + kGroundRadiusKm), 0.0f);
                const f32 sunUp = std::clamp((r * towardSun.y + way * towardLight) / distance, -1.0f, 1.0f);

                const Matter matter = MatterAt(here, haze);
                const glm::vec3 arrives = ShareArriving(here, sunUp, haze);
                const glm::vec3 stays = glm::exp(-matter.Loses * step);
                const glm::vec3 weight = through * (1.0f - stays) / glm::max(matter.Loses, glm::vec3(1.0e-9f));
                parts.Air += weight * matter.AirScatters * arrives;
                parts.Haze += weight * matter.HazeScatters * arrives;
                if (glow)
                {
                    const f32 row = std::clamp((sunUp - kGlowLowestSun) / (1.0f - kGlowLowestSun), 0.0f, 1.0f) * static_cast<f32>(kGlowRows - 1);
                    const u32 k = std::min(static_cast<u32>(row), kGlowRows - 2u);
                    const f32 f = row - static_cast<f32>(k);
                    const glm::vec3 scatters = weight * (matter.AirScatters + matter.HazeScatters);
                    parts.Glow += scatters * glm::mix(glow->Sky[k], glow->Sky[k + 1], f);
                    parts.Ground += scatters * glm::mix(glow->Ground[k], glow->Ground[k + 1], f);
                }
                through *= stays;
            }
            if (ray.MeetsGround)
            {
                const f32 over = aboveGround + ray.Length * ray.Length + 2.0f * r * direction.y * ray.Length;
                const f32 distance = std::sqrt(std::max(kGroundRadiusKm * kGroundRadiusKm + over, 1.0f));
                const f32 sunUp = std::clamp((r * towardSun.y + ray.Length * towardLight) / distance, -1.0f, 1.0f);
                parts.Ground += through * ShareArriving(1.0e-3f, sunUp, haze) * (std::max(sunUp, 0.0f) / kPi);
            }
            return parts;
        }

        // Directions spread evenly over the sphere (a golden-angle spiral).
        [[nodiscard]] glm::vec3 SpiralDirection(u32 index, u32 count)
        {
            const f32 i = static_cast<f32>(index) + 0.5f;
            const f32 y = 1.0f - 2.0f * i / static_cast<f32>(count);
            const f32 turn = i * kPi * (3.0f - std::sqrt(5.0f));
            const f32 level = std::sqrt(std::max(1.0f - y * y, 0.0f));
            return { level * std::cos(turn), y, level * std::sin(turn) };
        }

        [[nodiscard]] glm::vec3 SunAt(f32 sine)
        {
            return { std::sqrt(std::max(1.0f - sine * sine, 0.0f)), sine, 0.0f };
        }

        // The share of an even light all round that the air sends back to a place.
        [[nodiscard]] glm::vec3 ShareReturned(f32 height, f32 haze)
        {
            const f32 r = kGroundRadiusKm + height;
            const f32 aboveGround = height * (2.0f * kGroundRadiusKm + height);
            glm::vec3 sum(0.0f);
            for (u32 d = 0; d < kGlowDirections; ++d)
            {
                const f32 up = SpiralDirection(d, kGlowDirections).y;
                const Ray ray = TraceAir(height, up);
                glm::vec3 through(1.0f);
                for (u32 i = 0; i < kGlowSteps; ++i)
                {
                    const f32 a = static_cast<f32>(i) / static_cast<f32>(kGlowSteps);
                    const f32 b = static_cast<f32>(i + 1) / static_cast<f32>(kGlowSteps);
                    const f32 way = 0.5f * (a * a + b * b) * ray.Length;
                    const f32 step = (b * b - a * a) * ray.Length;
                    const f32 over = aboveGround + way * way + 2.0f * r * up * way;
                    const f32 distance = std::sqrt(std::max(kGroundRadiusKm * kGroundRadiusKm + over, 1.0f));
                    const Matter matter = MatterAt(std::max(over / (distance + kGroundRadiusKm), 0.0f), haze);
                    const glm::vec3 stays = glm::exp(-matter.Loses * step);
                    sum += through * (matter.AirScatters + matter.HazeScatters) * (1.0f - stays) / glm::max(matter.Loses, glm::vec3(1.0e-9f));
                    through *= stays;
                }
            }
            return sum / static_cast<f32>(kGlowDirections);
        }

        [[nodiscard]] std::unique_ptr<GlowTable> BuildGlow(f32 height, f32 haze)
        {
            OLO_PROFILE_FUNCTION();
            auto glow = std::make_unique<GlowTable>();
            // Every further round of scattering returns the same share: a geometric series.
            const glm::vec3 rounds = 1.0f / glm::max(1.0f - ShareReturned(height, haze), glm::vec3(0.05f));
            GlowTable& out = *glow;
            ParallelFor("ClearAirGlow", static_cast<i32>(kGlowRows), 2, [&out, height, haze, rounds](i32 row)
                        {
                            const f32 sine = kGlowLowestSun + (1.0f - kGlowLowestSun) * static_cast<f32>(row) / static_cast<f32>(kGlowRows - 1);
                            const glm::vec3 sun = SunAt(sine);
                            glm::vec3 sky(0.0f);
                            glm::vec3 ground(0.0f);
                            for (u32 d = 0; d < kGlowDirections; ++d)
                            {
                                const Parts parts = March(height, SpiralDirection(d, kGlowDirections), sun, haze, nullptr, kGlowSteps);
                                sky += (parts.Air + parts.Haze) / (4.0f * kPi);
                                ground += parts.Ground;
                            }
                            out.Sky[static_cast<sizet>(row)] = sky / static_cast<f32>(kGlowDirections) * rounds;
                            out.Ground[static_cast<sizet>(row)] = ground / static_cast<f32>(kGlowDirections) * rounds;
                        });
            return glow;
        }

        // Where a direction falls in a table: two rows and two turns.
        struct Place
        {
            u32 Row = 0;
            f32 AlongRow = 0.0f;
            u32 Turn = 0;
            f32 AlongTurn = 0.0f;
        };

        [[nodiscard]] Place PlaceOf(const glm::vec3& direction, const glm::vec3& towardSun, f32 horizon)
        {
            Place place;
            const f32 elevation = std::asin(std::clamp(direction.y, -1.0f, 1.0f));
            const bool sky = elevation >= horizon;
            const f32 span = 0.5f * kPi + (sky ? -horizon : horizon);
            const f32 share = std::sqrt(std::clamp(std::abs(elevation - horizon) / span, 0.0f, 1.0f));
            const u32 rows = sky ? SkyTable::kSkyRows : SkyTable::kGroundRows;
            const f32 row = share * static_cast<f32>(rows - 1);
            const u32 low = std::min(static_cast<u32>(row), rows - 2u);
            place.Row = low + (sky ? 0u : SkyTable::kSkyRows);
            place.AlongRow = row - static_cast<f32>(low);

            const f32 lengths = std::sqrt((direction.x * direction.x + direction.z * direction.z) *
                                          (towardSun.x * towardSun.x + towardSun.z * towardSun.z));
            const f32 cosTurn = lengths > 1.0e-6f ? (direction.x * towardSun.x + direction.z * towardSun.z) / lengths : 1.0f;
            const f32 turn = std::clamp(0.5f - 0.5f * cosTurn, 0.0f, 1.0f) * static_cast<f32>(SkyTable::kTurns - 1);
            place.Turn = std::min(static_cast<u32>(turn), SkyTable::kTurns - 2u);
            place.AlongTurn = turn - static_cast<f32>(place.Turn);
            return place;
        }

        template<typename T>
        [[nodiscard]] glm::vec3 Read(const std::array<T, SkyTable::kTexels>& texels, const Place& place)
        {
            const sizet at = static_cast<sizet>(place.Row) * SkyTable::kTurns + place.Turn;
            const glm::vec3 low = glm::mix(glm::vec3(texels[at]), glm::vec3(texels[at + 1]), place.AlongTurn);
            const glm::vec3 high = glm::mix(glm::vec3(texels[at + SkyTable::kTurns]), glm::vec3(texels[at + SkyTable::kTurns + 1]), place.AlongTurn);
            return glm::mix(low, high, place.AlongRow);
        }

        // One table for one step of haze, height and sun height. The ground's part is
        // kept apart, for a brightness of 1, so that its brightness is not a step too.
        struct Slice
        {
            std::array<glm::vec3, SkyTable::kTexels> Air;
            std::array<glm::vec3, SkyTable::kTexels> Haze;
            std::array<glm::vec3, SkyTable::kTexels> Glow;
            std::array<glm::vec3, SkyTable::kTexels> Ground;
            glm::vec3 LevelSky = glm::vec3(0.0f);
            glm::vec3 LevelGround = glm::vec3(0.0f);
            glm::vec3 MeanSky = glm::vec3(0.0f);
            glm::vec3 MeanGround = glm::vec3(0.0f);
            u64 LastUsed = 0;
        };

        [[nodiscard]] std::unique_ptr<Slice> BuildSlice(f32 height, f32 haze, f32 sunElevation, const GlowTable& glow)
        {
            OLO_PROFILE_FUNCTION();
            auto slice = std::make_unique<Slice>();
            Slice& out = *slice;
            const f32 horizon = HorizonRadians(height);
            const glm::vec3 sun = SunAt(std::sin(sunElevation));
            ParallelFor("ClearAirSlice", static_cast<i32>(SkyTable::kSkyRows + SkyTable::kGroundRows), 4,
                        [&out, &glow, height, haze, horizon, sun](i32 index)
                        {
                            const auto row = static_cast<u32>(index);
                            const bool sky = row < SkyTable::kSkyRows;
                            const f32 share = sky ? static_cast<f32>(row) / static_cast<f32>(SkyTable::kSkyRows - 1)
                                                  : static_cast<f32>(row - SkyTable::kSkyRows) / static_cast<f32>(SkyTable::kGroundRows - 1);
                            // The two rows at the horizon stand a hair apart, on either side of it.
                            constexpr f32 kHair = 1.0e-4f;
                            const f32 elevation = sky ? std::max(horizon + (0.5f * kPi - horizon) * share * share, horizon + kHair)
                                                      : std::min(horizon - (0.5f * kPi + horizon) * share * share, horizon - kHair);
                            for (u32 turn = 0; turn < SkyTable::kTurns; ++turn)
                            {
                                const f32 cosTurn = 1.0f - 2.0f * static_cast<f32>(turn) / static_cast<f32>(SkyTable::kTurns - 1);
                                const f32 sinTurn = std::sqrt(std::max(1.0f - cosTurn * cosTurn, 0.0f));
                                const f32 level = std::cos(elevation);
                                const Parts parts = March(height, { level * cosTurn, std::sin(elevation), level * sinTurn }, sun, haze, &glow, kRaySteps);
                                const sizet at = static_cast<sizet>(row) * SkyTable::kTurns + turn;
                                out.Air[at] = parts.Air;
                                out.Haze[at] = parts.Haze;
                                out.Glow[at] = parts.Glow;
                                out.Ground[at] = parts.Ground;
                            }
                        });

            constexpr u32 kDirections = 1024;
            for (u32 d = 0; d < kDirections; ++d)
            {
                const glm::vec3 direction = SpiralDirection(d, kDirections);
                const Place place = PlaceOf(direction, sun, horizon);
                const f32 cosAngle = glm::dot(direction, sun);
                const glm::vec3 sky = Read(out.Air, place) * AirPhase(cosAngle) + Read(out.Haze, place) * HazePhase(cosAngle) + Read(out.Glow, place);
                const glm::vec3 ground = Read(out.Ground, place);
                out.MeanSky += sky;
                out.MeanGround += ground;
                if (direction.y > 0.0f)
                {
                    out.LevelSky += sky * direction.y;
                    out.LevelGround += ground * direction.y;
                }
            }
            out.MeanSky /= static_cast<f32>(kDirections);
            out.MeanGround /= static_cast<f32>(kDirections);
            out.LevelSky *= 4.0f * kPi / static_cast<f32>(kDirections);
            out.LevelGround *= 4.0f * kPi / static_cast<f32>(kDirections);
            return slice;
        }

        // The two steps a value lies between, and how far along.
        struct Between
        {
            u32 Low = 0;
            f32 Along = 0.0f;
        };

        [[nodiscard]] Between FindSteps(std::span<const f32> nodes, f32 value)
        {
            const auto above = std::upper_bound(nodes.begin(), nodes.end(), value);
            const auto low = static_cast<u32>(std::clamp<std::ptrdiff_t>(above - nodes.begin() - 1, 0, static_cast<std::ptrdiff_t>(nodes.size()) - 2));
            const f32 along = (value - nodes[low]) / (nodes[low + 1] - nodes[low]);
            return { low, std::clamp(along, 0.0f, 1.0f) };
        }

        // What has been computed so far. A pure function's memory: what it holds
        // depends on the key alone, so no scene, view or test can leave it wrong.
        class SliceStore
        {
          public:
            [[nodiscard]] const Slice& Get(u32 haze, u32 height, u32 sun)
            {
                const u32 key = (haze << 16u) | (height << 8u) | sun;
                auto& slice = m_Slices[key];
                if (!slice)
                {
                    slice = BuildSlice(kHeightNodes[height], kHazeNodes[haze], kSunNodes[sun] * kDegToRad, GetGlow(haze, height));
                    ++m_Built;
                }
                slice->LastUsed = ++m_Uses;
                return *slice;
            }

            // Between two mixes, never inside one: a mix holds references.
            void DropOldest()
            {
                while (m_Slices.size() > kMostSlices)
                {
                    auto oldest = m_Slices.begin();
                    for (auto it = m_Slices.begin(); it != m_Slices.end(); ++it)
                    {
                        if (it->second->LastUsed < oldest->second->LastUsed)
                            oldest = it;
                    }
                    m_Slices.erase(oldest);
                }
            }

            [[nodiscard]] const GlowTable& GetGlow(u32 haze, u32 height)
            {
                auto& glow = m_Glows[(haze << 8u) | height];
                if (!glow)
                    glow = BuildGlow(kHeightNodes[height], kHazeNodes[haze]);
                return *glow;
            }

            [[nodiscard]] u64 GetBuilt() const
            {
                return m_Built;
            }

          private:
            std::unordered_map<u32, std::unique_ptr<Slice>> m_Slices;
            std::unordered_map<u32, std::unique_ptr<GlowTable>> m_Glows; // at most one for each step of haze and of height
            u64 m_Uses = 0;
            u64 m_Built = 0;
        };

        struct SharedStore
        {
            std::mutex Mutex;
            SliceStore Slices;
        };

        [[nodiscard]] SharedStore& GetStore()
        {
            static SharedStore s_Store;
            return s_Store;
        }
    } // namespace

    f32 HazeFromTurbidity(f32 turbidity)
    {
        // Turbidity counts vertical optical depths at 550 nm: (air + haze) / air.
        constexpr f32 kAirDepth = kAirScatter.y * kAirThins;
        constexpr f32 kHazeDepth = kHazeLoss * kHazeThins;
        const f32 sane = std::isfinite(turbidity) ? turbidity : 2.5f;
        return std::clamp((sane - 1.0f) * kAirDepth / kHazeDepth, 0.0f, kMostHaze);
    }

    Air Sanitize(const Air& air)
    {
        const Air fallback;
        Air sane;
        sane.Haze = std::isfinite(air.Haze) ? std::clamp(air.Haze, 0.0f, kMostHaze) : fallback.Haze;
        sane.HeightKm = std::isfinite(air.HeightKm) ? std::clamp(air.HeightKm, 0.0f, kHighestViewerKm) : fallback.HeightKm;
        sane.GroundBrightness = std::isfinite(air.GroundBrightness) ? std::clamp(air.GroundBrightness, 0.0f, 1.0f) : fallback.GroundBrightness;
        return sane;
    }

    f32 HorizonRadians(f32 heightKm)
    {
        return -std::acos(std::clamp(kGroundRadiusKm / (kGroundRadiusKm + std::max(heightKm, 0.0f)), 0.0f, 1.0f));
    }

    glm::vec3 Sunlight(const Air& air, f32 sunElevationRadians)
    {
        if (!std::isfinite(sunElevationRadians))
            return glm::vec3(0.0f);
        const Air sane = Sanitize(air);
        const f32 horizon = HorizonRadians(sane.HeightKm);
        // The share of the disc that is above the horizon.
        const f32 risen = std::clamp((sunElevationRadians - horizon) / (2.0f * kSunRadiusRadians) + 0.5f, 0.0f, 1.0f);
        if (risen <= 0.0f)
            return glm::vec3(0.0f);
        const f32 up = std::sin(std::max(sunElevationRadians, horizon + 1.0e-4f));
        return kSunColour * ShareArriving(sane.HeightKm, up, sane.Haze) * (risen * risen * (3.0f - 2.0f * risen));
    }

    SkyTable MixSkyTable(const Air& air, f32 sunElevationRadians)
    {
        OLO_PROFILE_FUNCTION();

        const Air sane = Sanitize(air);
        SkyTable table;
        table.Horizon = HorizonRadians(sane.HeightKm);
        const f32 sunDegrees = std::isfinite(sunElevationRadians) ? sunElevationRadians / kDegToRad : -90.0f;
        if (sunDegrees < kSunNodes.front())
            return table; // the sun lights no air a viewer can see

        const Between haze = FindSteps(kHazeNodes, sane.Haze);
        const Between height = FindSteps(kHeightNodes, sane.HeightKm);
        const Between sun = FindSteps(kSunNodes, sunDegrees);

        SharedStore& store = GetStore();
        const std::scoped_lock lock(store.Mutex);
        for (u32 corner = 0; corner < 8u; ++corner)
        {
            const u32 h = corner & 1u;
            const u32 v = (corner >> 1u) & 1u;
            const u32 s = (corner >> 2u) & 1u;
            const f32 weight = (h != 0u ? haze.Along : 1.0f - haze.Along) * (v != 0u ? height.Along : 1.0f - height.Along) *
                               (s != 0u ? sun.Along : 1.0f - sun.Along);
            if (weight <= 0.0f)
                continue;
            const Slice& slice = store.Slices.Get(haze.Low + h, height.Low + v, sun.Low + s);
            const glm::vec3 light = kSunColour * weight;
            const f32 ground = sane.GroundBrightness;
            for (u32 i = 0; i < SkyTable::kTexels; ++i)
            {
                table.Air[i] += glm::vec4(slice.Air[i] * light, 0.0f);
                table.Haze[i] += glm::vec4(slice.Haze[i] * light, 0.0f);
                table.Even[i] += glm::vec4((slice.Glow[i] + slice.Ground[i] * ground) * light, 0.0f);
            }
            table.LevelLight += (slice.LevelSky + slice.LevelGround * ground) * light;
            table.MeanLight += (slice.MeanSky + slice.MeanGround * ground) * light;
        }
        store.Slices.DropOldest();
        return table;
    }

    glm::vec3 SkyRadiance(const SkyTable& table, const glm::vec3& direction, const glm::vec3& towardSun)
    {
        return SkyRadiance(table.Air, table.Haze, table.Even, table.Horizon, direction, towardSun);
    }

    glm::vec3 SkyRadiance(const std::array<glm::vec4, SkyTable::kTexels>& air, const std::array<glm::vec4, SkyTable::kTexels>& haze,
                          const std::array<glm::vec4, SkyTable::kTexels>& even, f32 horizon,
                          const glm::vec3& direction, const glm::vec3& towardSun)
    {
        const Place place = PlaceOf(direction, towardSun, horizon);
        const f32 cosAngle = std::clamp(glm::dot(direction, towardSun), -1.0f, 1.0f);
        return Read(air, place) * AirPhase(cosAngle) + Read(haze, place) * HazePhase(cosAngle) + Read(even, place);
    }

    glm::vec3 SkyRadianceAlongRay(const Air& air, const glm::vec3& direction, const glm::vec3& towardSun, u32 steps)
    {
        const Air sane = Sanitize(air);
        const std::unique_ptr<GlowTable> glow = BuildGlow(sane.HeightKm, sane.Haze);
        const Parts parts = March(sane.HeightKm, direction, towardSun, sane.Haze, glow.get(), std::max(steps, 1u));
        const f32 cosAngle = std::clamp(glm::dot(direction, towardSun), -1.0f, 1.0f);
        return kSunColour * (parts.Air * AirPhase(cosAngle) + parts.Haze * HazePhase(cosAngle) + parts.Glow + parts.Ground * sane.GroundBrightness);
    }

    u64 GetSliceBuildCount()
    {
        SharedStore& store = GetStore();
        const std::scoped_lock lock(store.Mutex);
        return store.Slices.GetBuilt();
    }
} // namespace OloEngine::ClearAir
