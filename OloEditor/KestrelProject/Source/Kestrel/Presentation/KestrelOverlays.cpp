#include "OloEnginePCH.h"

#include "Kestrel/Presentation/KestrelOverlays.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelGeoReference.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <mono/metadata/appdomain.h>
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace Kestrel::Overlays
{
    using namespace OloEngine;

    namespace
    {
        // Run-difficulty fields are painted at this many cells across the parcel:
        // about 10 m per cell on the slice's 10 km terrain, two or more across a run.
        constexpr u32 kRunFieldCells = 1024;
        // A coarser height field's gradients are resampled to this many cells across:
        // the engine's bake resolution, so a band boundary steps by one texel (5 m on
        // the slice), which the texture's filtering then softens.
        constexpr u32 kSlopeFieldCells = 2048;
        // Issues listed per run in the notes; the rest are counted.
        constexpr i32 kIssuesPerRun = 3;

        // The grade patterns, by rank order. On the run overlay the status classes below
        // take the remaining patterns, so a run's state never depends on colour alone.
        // The slope overlay has no status classes and also uses those (all but its
        // "steeper than any grade" dots). More grades than patterns share one, and the
        // notes say which.
        constexpr std::array kGradePatterns{ TerrainOverlayPattern::Solid, TerrainOverlayPattern::Diagonal,
                                             TerrainOverlayPattern::AntiDiagonal, TerrainOverlayPattern::Vertical };
        constexpr std::array kSlopePatterns{ TerrainOverlayPattern::Solid, TerrainOverlayPattern::Diagonal,
                                             TerrainOverlayPattern::AntiDiagonal, TerrainOverlayPattern::Vertical,
                                             TerrainOverlayPattern::Horizontal, TerrainOverlayPattern::CrossHatch };

        // A note naming the classes that share a pattern, or nothing when none do.
        void NoteSharedPatterns(const TerrainOverlayLegend& legend, TArray<FString>& notes)
        {
            for (i32 i = 0; i < legend.Classes.Num(); ++i)
            {
                for (i32 j = i + 1; j < legend.Classes.Num(); ++j)
                {
                    if (legend.Classes[i].Pattern == legend.Classes[j].Pattern)
                        notes.Add(FString(std::format("\"{}\" and \"{}\" share the {} pattern: tell them apart by colour or label.",
                                                      std::string_view(legend.Classes[i].Label), std::string_view(legend.Classes[j].Label),
                                                      DescribePattern(legend.Classes[i].Pattern))));
                }
            }
        }
        constexpr auto kInvalidPattern = TerrainOverlayPattern::Dots;
        constexpr auto kEasierPattern = TerrainOverlayPattern::CrossHatch;
        // Shares a grade's pattern when there are four grades; the notes then say so.
        constexpr auto kOtherGradePattern = TerrainOverlayPattern::Vertical;
        constexpr auto kHarderPattern = TerrainOverlayPattern::Horizontal;

        struct Grade
        {
            std::string_view Id;
            std::string_view Name;
            std::string_view Convention;
            i64 Rank = 0;
            f64 MaxGradient = 0.0;
            glm::vec3 Color{ 0.5f };
        };

        // The piste rules, easiest first.
        TArray<Grade> Grades(const ContentDatabase& content)
        {
            TArray<Grade> grades;
            for (const ContentDefinition* rule : content.GetDefinitions(Content::kPisteRule))
            {
                Grade grade;
                grade.Id = std::string_view(rule->Id);
                grade.Convention = rule->GetString("Convention").value_or("");
                grade.Name = rule->GetString("Name").value_or(grade.Id);
                grade.Rank = rule->GetInteger("Rank").value_or(0);
                grade.MaxGradient = rule->GetNumber("MaxGradientPercent").value_or(0.0);
                if (const auto color = rule->GetVec4("Color"))
                    grade.Color = glm::clamp(glm::vec3(*color), glm::vec3(0.0f), glm::vec3(1.0f));
                grades.Add(grade);
            }
            std::sort(grades.begin(), grades.end(), [](const Grade& a, const Grade& b)
                      {
                          if (a.Rank != b.Rank)
                              return a.Rank < b.Rank;
                          if (a.MaxGradient < b.MaxGradient || b.MaxGradient < a.MaxGradient)
                              return a.MaxGradient < b.MaxGradient;
                          return a.Id < b.Id; });
            return grades;
        }

        // A slope map has one set of bands. Follow the sketch's convention,
        // falling back to the first in the tool's region ordering.
        TArray<Grade> SlopeGrades(const ContentDatabase& content, u64 rating)
        {
            auto grades = Grades(content);
            if (grades.IsEmpty())
                return grades;
            const auto* selected = content.Find(ContentRef{ rating });
            const auto first = std::ranges::min_element(grades, {}, &Grade::Convention);
            const auto convention = selected && selected->Type.ToView() == Content::kPisteRule
                                        ? selected->GetString("Convention").value_or(first->Convention)
                                        : first->Convention;
            grades.RemoveAll([&](const Grade& grade)
                             { return grade.Convention != convention; });
            return grades;
        }

        i32 FindGrade(const TArray<Grade>& grades, std::string_view id)
        {
            for (i32 i = 0; i < grades.Num(); ++i)
            {
                if (grades[i].Id == id)
                    return i;
            }
            return -1;
        }

        std::string GradeName(const TArray<Grade>& grades, std::string_view id)
        {
            if (id.empty())
                return "none";
            const i32 at = FindGrade(grades, id);
            return at >= 0 ? std::string(grades[at].Name) : std::format("unknown grade {}", id);
        }

        std::string Percent(f64 value)
        {
            return std::format("{:g} %", value);
        }

        // ── Run difficulty ──────────────────────────────────────────────────

        enum class RunState : u8
        {
            AsAdvertised,
            AdvertisedHarder,
            AdvertisedOtherGrade,
            AdvertisedEasier,
            Invalid
        };

        struct RunClasses
        {
            u8 Invalid = 0;
            u8 Easier = 0;
            u8 Harder = 0;
            // Only in a legend that needs it (OtherGradeClassNeeded): then the next class.
            u8 OtherGrade = 0;
        };

        RunClasses StatusClasses(const TArray<Grade>& grades)
        {
            const auto first = static_cast<u8>(grades.Num());
            return { first, static_cast<u8>(first + 1), static_cast<u8>(first + 2), static_cast<u8>(first + 3) };
        }

        struct RunAssessment
        {
            RunState State = RunState::AsAdvertised;
            i32 Assessed = -1;
            TArray<PisteNetwork::GeometryIssue> Issues;
            bool WidthUnchecked = false;
        };

        RunAssessment Assess(const PisteNetwork::Network& network, const PisteNetwork::NamedPiste& piste, const TArray<Grade>& grades,
                             const ContentDatabase& content)
        {
            RunAssessment result;
            result.Assessed = FindGrade(grades, std::string_view(piste.Assessed));
            // The construction tool supplies a minimum even when the regional
            // rules omit one. Unbound lab corridors may lack a width policy.
            const bool built = !piste.Segments.IsEmpty() && network.GetCorridors().at(piste.Segments[0]).Edge.ConstructionObject != 0;
            for (const auto& issue : network.ValidatePiste(piste.Key, built ? PisteNetwork::kTrailMinimumWidthCm : 0, content))
            {
                if (issue.Reason == PisteNetwork::GeometryReason::InvalidMinimumWidth)
                    result.WidthUnchecked = true;
                else
                    result.Issues.Add(issue);
            }
            const i32 advertised = FindGrade(grades, std::string_view(piste.Advertised));
            if (!result.Issues.IsEmpty() || result.Assessed < 0 || advertised < 0)
                result.State = RunState::Invalid;
            else
            {
                switch (CompareGrades(std::string_view(piste.Advertised), grades[advertised].Rank, std::string_view(piste.Assessed),
                                      grades[result.Assessed].Rank))
                {
                    case GradeComparison::Same:
                        break;
                    case GradeComparison::AdvertisedEasier:
                        result.State = RunState::AdvertisedEasier;
                        break;
                    case GradeComparison::AdvertisedHarder:
                        result.State = RunState::AdvertisedHarder;
                        break;
                    case GradeComparison::AdvertisedOtherGradeOfTheSameRank:
                        result.State = RunState::AdvertisedOtherGrade;
                        break;
                }
            }
            return result;
        }

        u8 ClassOf(const RunAssessment& run, const RunClasses& status)
        {
            switch (run.State)
            {
                case RunState::Invalid:
                    return status.Invalid;
                case RunState::AdvertisedEasier:
                    return status.Easier;
                case RunState::AdvertisedHarder:
                    return status.Harder;
                case RunState::AdvertisedOtherGrade:
                    return status.OtherGrade;
                case RunState::AsAdvertised:
                    break;
            }
            return static_cast<u8>(run.Assessed);
        }

        // The legend has the "another grade of the same rank" class only when a run needs it.
        bool OtherGradeClassNeeded(const PisteNetwork::Network* network, const TArray<Grade>& grades, const ContentDatabase& content)
        {
            if (!network)
                return false;
            for (const auto& [key, piste] : network->GetPistes())
            {
                if (Assess(*network, piste, grades, content).State == RunState::AdvertisedOtherGrade)
                    return true;
            }
            return false;
        }

        std::string DescribeRun(const PisteNetwork::NamedPiste& piste, const RunAssessment& run, const TArray<Grade>& grades)
        {
            const std::string name = piste.Name.IsEmpty() ? std::format("Run {}", piste.Key) : std::string(std::string_view(piste.Name));
            std::string line = std::format("{}: advertised {}, assessed {}", name, GradeName(grades, std::string_view(piste.Advertised)),
                                           GradeName(grades, std::string_view(piste.Assessed)));
            if (!piste.Current.IsEmpty() && std::string_view(piste.Current) != std::string_view(piste.Assessed))
                line += std::format(", today {}", GradeName(grades, std::string_view(piste.Current)));
            switch (run.State)
            {
                case RunState::AsAdvertised:
                    line += ". As advertised.";
                    break;
                case RunState::AdvertisedEasier:
                    line += ". Advertised easier than it is: guests expect an easier run.";
                    break;
                case RunState::AdvertisedHarder:
                    line += ". Advertised harder than it is.";
                    break;
                case RunState::AdvertisedOtherGrade:
                    line += ". Advertised as another grade of the same rank: the rules do not say which is harder.";
                    break;
                case RunState::Invalid:
                    line += ". Invalid:";
                    if (run.Issues.IsEmpty())
                        line += " its assessed or advertised grade is not a known piste rule.";
                    for (i32 i = 0; i < std::min(run.Issues.Num(), kIssuesPerRun); ++i)
                    {
                        const auto& issue = run.Issues[i];
                        std::string_view reason = PisteNetwork::Describe(issue.Reason);
                        if (reason.ends_with('.'))
                            reason.remove_suffix(1);
                        line += std::format(" {} (segment {}, sample {}).", reason, issue.Segment, issue.SampleIndex);
                    }
                    if (run.Issues.Num() > kIssuesPerRun)
                        line += std::format(" And {} more.", run.Issues.Num() - kIssuesPerRun);
                    break;
            }
            return line;
        }

        // The parcel terrain: its entity and its local frame, so world centimetres
        // can be placed in the field.
        struct ParcelTerrain
        {
            Entity Terrain;
            glm::mat4 WorldToLocal{ 1.0f };
            glm::vec2 Extent{ 0.0f };
        };

        bool FindParcelTerrain(const Scene& scene, ParcelTerrain& out, std::string& reason)
        {
            const auto* site = Construction::Find(scene);
            if (!site)
            {
                reason = "The world has no construction site.";
                return false;
            }
            const auto entity = scene.TryGetEntityWithUUID(UUID(site->Parcel));
            if (!entity || !entity->HasComponent<TerrainComponent>())
            {
                reason = "The construction parcel has no terrain.";
                return false;
            }
            const auto& terrain = entity->GetComponent<TerrainComponent>();
            const glm::mat4 inverse = glm::inverse(scene.GetWorldTransform(static_cast<entt::entity>(*entity)));
            if (!Math::IsFinite(inverse) || !std::isfinite(terrain.m_WorldSizeX) || !std::isfinite(terrain.m_WorldSizeZ) ||
                !(terrain.m_WorldSizeX > 0.0f) || !(terrain.m_WorldSizeZ > 0.0f))
            {
                reason = "The parcel terrain has an invalid transform or size.";
                return false;
            }
            out = { *entity, inverse, { terrain.m_WorldSizeX, terrain.m_WorldSizeZ } };
            return true;
        }

        bool RunField(const Scene& scene, TerrainOverlayField& field, u64& terrainId, std::string& reason)
        {
            ParcelTerrain parcel;
            if (!FindParcelTerrain(scene, parcel, reason))
                return false;
            const auto content = Content::ForScene(scene, &reason);
            if (!content)
                return false;
            terrainId = static_cast<u64>(parcel.Terrain.GetUUID());
            // Square cells in the terrain's local metres, kRunFieldCells along its longer side,
            // so a corridor's width means the same across and along the parcel.
            const f32 longer = std::max(parcel.Extent.x, parcel.Extent.y);
            const auto cellsAlong = [&](f32 extent)
            { return std::max(1u, static_cast<u32>(std::lround(static_cast<f32>(kRunFieldCells) * extent / longer))); };
            field = TerrainOverlayField::Empty(cellsAlong(parcel.Extent.x), cellsAlong(parcel.Extent.y));
            const auto* network = PisteNetwork::Find(scene);
            if (!network)
                return true;

            const TArray<Grade> grades = Grades(*content);
            const RunClasses status = StatusClasses(grades);
            // Paint the least severe first, so a problem on a shared segment shows.
            struct Painted
            {
                RunState State;
                u8 Class;
                const PisteNetwork::NamedPiste* Piste;
            };
            TArray<Painted> runs;
            for (const auto& [key, piste] : network->GetPistes())
            {
                const RunAssessment run = Assess(*network, piste, grades, *content);
                runs.Add({ run.State, ClassOf(run, status), &piste });
            }
            std::stable_sort(runs.begin(), runs.end(), [](const Painted& a, const Painted& b)
                             { return a.State < b.State; });

            const glm::vec2 cellsPerMetre = glm::vec2(static_cast<f32>(field.Width), static_cast<f32>(field.Height)) / parcel.Extent;
            // A run is placed in plan view: its sample's world XZ is the terrain surface point
            // straight above or below it. A surface point (x, h(x, z), z) in local metres
            // lands at world XZ = A (x, z) + b h + t; for a level terrain b is zero and this
            // is exact at once, for a tilted one the height is solved for by iteration.
            const glm::mat4 localToWorld = glm::inverse(parcel.WorldToLocal);
            const glm::mat2 a(glm::vec2(localToWorld[0].x, localToWorld[0].z), glm::vec2(localToWorld[2].x, localToWorld[2].z));
            const glm::vec2 b(localToWorld[1].x, localToWorld[1].z);
            const glm::vec2 t(localToWorld[3].x, localToWorld[3].z);
            const f32 determinant = glm::determinant(a);
            if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12f)
            {
                reason = "The parcel terrain's transform folds its ground plane, so runs cannot be placed on it.";
                return false;
            }
            const glm::mat2 inverseA = glm::inverse(a);
            const auto& surface = parcel.Terrain.GetComponent<TerrainComponent>();
            const Ref<TerrainData> heights = surface.m_TerrainData;
            const auto heightAt = [&](glm::vec2 local)
            {
                if (!heights)
                    return 0.0f;
                const glm::vec2 uv = glm::clamp(local / parcel.Extent, glm::vec2(0.0f), glm::vec2(1.0f));
                return heights->GetHeightAt(uv.x, uv.y) * surface.m_HeightScale;
            };
            // Near a point, a local step d moves the surface's world XZ by J d,
            // J = A + b (grad h)^T: the tilt and the height field's slope together.
            const glm::mat2 metresPerCell(glm::vec2(1.0f / cellsPerMetre.x, 0.0f), glm::vec2(0.0f, 1.0f / cellsPerMetre.y));
            const f32 step = 0.5f * std::max(parcel.Extent.x, parcel.Extent.y) / static_cast<f32>(kRunFieldCells);
            const auto planJacobian = [&](glm::vec2 local)
            {
                const glm::vec2 gradient((heightAt(local + glm::vec2(step, 0.0f)) - heightAt(local - glm::vec2(step, 0.0f))) / (2.0f * step),
                                         (heightAt(local + glm::vec2(0.0f, step)) - heightAt(local - glm::vec2(0.0f, step))) / (2.0f * step));
                return a + glm::outerProduct(b, gradient);
            };
            const auto planOf = [&](glm::vec2 local)
            { return a * local + b * heightAt(local) + t; };
            bool unplaced = false;
            // Newton's method on the plan map from a seed, each step halved until it gets
            // closer (down to 2^-30 of it: near a cliff the map almost folds and a full step
            // overshoots far). Returns the point and its plan residual in metres.
            const auto newton = [&](glm::vec2 local, glm::vec2 target)
            {
                f32 residual = glm::length(planOf(local) - target);
                for (i32 i = 0; i < 64 && !(residual < 1e-3f); ++i)
                {
                    const glm::mat2 jacobian = planJacobian(local);
                    if (!(std::abs(glm::determinant(jacobian)) > 1e-12f))
                        break; // the surface folds in plan here
                    const glm::vec2 delta = glm::inverse(jacobian) * (planOf(local) - target);
                    f32 scale = 1.0f;
                    glm::vec2 next = local - delta;
                    f32 nextResidual = glm::length(planOf(next) - target);
                    while (!(nextResidual < residual) && scale > 0x1p-30f)
                    {
                        scale *= 0.5f;
                        next = local - scale * delta;
                        nextResidual = glm::length(planOf(next) - target);
                    }
                    if (!(nextResidual < residual))
                        break;
                    local = next;
                    residual = nextResidual;
                }
                return std::pair{ local, residual };
            };
            // Samples are absolute world centimetres; the terrain's transform is in the
            // scene's rebased frame, so move each sample into it first. The local point
            // whose surface lies at the sample's plan position is found by Newton's method
            // from the level guess; where that stalls, from where a fixed-point iteration
            // gets to, then from the closest point of a coarse grid over the parcel. Only a
            // residual still over a centimetre is an overhang: no surface point lies there
            // without the surface folding over itself in plan.
            const auto toCell = [&](const PisteNetwork::Sample& sample)
            {
                const glm::vec3 absolute(static_cast<f32>(sample.Position.X) * 0.01f, 0.0f, static_cast<f32>(sample.Position.Z) * 0.01f);
                const glm::vec3 rebased = scene.AbsoluteToRebased(absolute);
                const glm::vec2 target(rebased.x, rebased.z);
                const glm::vec2 level = inverseA * (target - t);
                auto [local, residual] = newton(level, target);
                if (!(residual < 0.01f))
                {
                    glm::vec2 fixedPoint = level;
                    for (i32 i = 0; i < 64; ++i)
                        fixedPoint = inverseA * (target - t - b * heightAt(fixedPoint));
                    if (const auto [found, error] = newton(fixedPoint, target); error < residual)
                    {
                        local = found;
                        residual = error;
                    }
                }
                if (!(residual < 0.01f))
                {
                    constexpr i32 kGrid = 64;
                    glm::vec2 seed = local;
                    f32 seedError = residual;
                    for (i32 z = 0; z <= kGrid; ++z)
                    {
                        for (i32 x = 0; x <= kGrid; ++x)
                        {
                            const glm::vec2 candidate = parcel.Extent * glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) / static_cast<f32>(kGrid);
                            if (const f32 error = glm::length(planOf(candidate) - target); error < seedError)
                            {
                                seed = candidate;
                                seedError = error;
                            }
                        }
                    }
                    if (const auto [found, error] = newton(seed, target); error < residual)
                    {
                        local = found;
                        residual = error;
                    }
                }
                if (!(residual < 0.01f))
                    unplaced = true;
                return local * cellsPerMetre;
            };
            // A width is world centimetres, measured in plan: each strip is measured
            // through J at its middle, so a scaled, rotated or tilted terrain, sloped or
            // not, paints the true width.
            constexpr f32 kHalfWidthMetresPerCm = 0.005f;
            for (const Painted& run : runs)
            {
                const u8 classIndex = run.Class;
                const PisteNetwork::NamedPiste* piste = run.Piste;
                for (const PisteNetwork::Id segment : piste->Segments)
                {
                    const auto corridor = network->GetCorridors().find(segment);
                    if (corridor == network->GetCorridors().end())
                        continue;
                    const auto& samples = corridor->second.Samples;
                    for (i32 i = 0; i + 1 < samples.Num(); ++i)
                    {
                        const glm::vec2 from = toCell(samples[i]);
                        const glm::vec2 to = toCell(samples[i + 1]);
                        const glm::mat2 jacobian = planJacobian((from + to) * 0.5f / cellsPerMetre);
                        // The surface folds over itself in plan here (the tilt and the slope
                        // turn it past vertical): its width has no plan measure.
                        if (!(glm::determinant(jacobian) * determinant > 0.0f))
                        {
                            unplaced = true;
                            continue;
                        }
                        const glm::mat2 cellToWorld = jacobian * metresPerCell;
                        // A strip off the field is painted as nothing and succeeds; a strip
                        // that cannot be measured (a degenerate metric) is a refusal.
                        if (!PaintStrip(field, from, to,
                                        static_cast<f32>(samples[i].Width) * kHalfWidthMetresPerCm,
                                        static_cast<f32>(samples[i + 1].Width) * kHalfWidthMetresPerCm, classIndex, cellToWorld))
                        {
                            reason = std::format("Run {} cannot be drawn: the parcel terrain's scale is too small to measure its width.",
                                                 piste->Key);
                            return false;
                        }
                    }
                }
            }
            if (unplaced)
            {
                reason = "The parcel terrain is tilted too steeply for its slopes: its surface overhangs in plan, so runs cannot be placed on it.";
                return false;
            }
            return true;
        }

        bool SlopeField(const Scene& scene, TerrainOverlayField& field, u64& terrainId, std::string& reason, u64 rating)
        {
            const auto* site = Construction::Find(scene);
            if (!site)
            {
                reason = "The world has no construction site.";
                return false;
            }
            const auto content = Content::ForScene(scene, &reason);
            if (!content)
                return false;
            TArray<f32> gradients;
            u32 cells = 0;
            if (!Construction::ReadParcelGradients(scene, *site, gradients, cells, reason))
                return false;
            TArray<f32> bounds;
            for (const Grade& grade : SlopeGrades(*content, rating))
            {
                const auto bound = static_cast<f32>(grade.MaxGradient);
                if (bound > 0.0f && (bounds.IsEmpty() || bound > bounds.Last()))
                    bounds.Add(bound);
            }
            // A coarse height field (the slice's 30 m DEM) banded cell by cell draws its
            // boundaries as 30 m stairs. Resampled first, they follow the gradient.
            u32 side = cells;
            if (cells < kSlopeFieldCells)
            {
                gradients = ResampleScalarField({ gradients.GetData(), static_cast<sizet>(gradients.Num()) }, cells, cells, kSlopeFieldCells,
                                                kSlopeFieldCells);
                side = kSlopeFieldCells;
            }
            field = ClassifyScalarField(side, side, { gradients.GetData(), static_cast<sizet>(gradients.Num()) },
                                        { bounds.GetData(), static_cast<sizet>(bounds.Num()) });
            if (!field.IsValid())
            {
                reason = "The piste rules' gradients do not form ascending bands.";
                return false;
            }
            terrainId = site->Parcel;
            return true;
        }

        // EXP-06 display bands. These are inspection aids, not opening rules.
        constexpr std::array kDepthUpperMm{ 0, 100, 300, 600, 1000, 1500 };

        void DescribeSnow(Kind kind, Description& out)
        {
            using Pattern = TerrainOverlayPattern;
            auto& legend = out.Legend;
            legend.Classes.Add({ "Bare", { 0.29f, 0.19f, 0.12f }, Pattern::Dots });
            if (kind == Kind::SnowDepth)
            {
                legend.Title = "Snow depth";
                legend.Classes.Add({ "Up to 10 cm", { 0.98f, 0.42f, 0.1f }, Pattern::CrossHatch });
                legend.Classes.Add({ "Over 10 to 30 cm", { 0.99f, 0.8f, 0.23f }, Pattern::Diagonal });
                legend.Classes.Add({ "Over 30 to 60 cm", { 0.12f, 0.75f, 0.58f }, Pattern::Vertical });
                legend.Classes.Add({ "Over 60 to 100 cm", { 0.09f, 0.51f, 0.92f }, Pattern::Horizontal });
                legend.Classes.Add({ "Over 100 to 150 cm", { 0.27f, 0.23f, 0.86f }, Pattern::AntiDiagonal });
                legend.Classes.Add({ "Over 150 cm", { 0.88f, 0.94f, 1.0f }, Pattern::Solid });
                out.Notes.Add("Settling and skier traffic can reduce depth even without a thaw.");
            }
            else
            {
                legend.Title = "Snow quality";
                legend.Classes.Add({ "Powder", { 0.91f, 0.96f, 1.0f }, Pattern::Solid });
                legend.Classes.Add({ "Packed", { 0.09f, 0.78f, 0.53f }, Pattern::Vertical });
                legend.Classes.Add({ "Crud", { 0.99f, 0.63f, 0.12f }, Pattern::Diagonal });
                legend.Classes.Add({ "Ice", { 0.65f, 0.29f, 0.95f }, Pattern::CrossHatch });
                legend.Classes.Add({ "Slush", { 0.91f, 0.17f, 0.34f }, Pattern::AntiDiagonal });
                legend.Classes.Add({ "Wet", { 0.11f, 0.48f, 0.96f }, Pattern::Horizontal });
                out.Notes.Add("Rain and thaw wet the surface. Refreezing can leave ice under new snow.");
            }
            out.Notes.Add("Weather updates the snow each game hour.");
        }

        bool SnowField(const Scene& scene, Kind kind, TerrainOverlayField& field, u64& terrain, std::string& reason)
        {
            const auto* mountain = Snow::Find(scene);
            const auto geo = GeoReference::Find(scene);
            if (!mountain || !geo || !scene.GetAllEntitiesWith<TerrainComponent>().contains(geo->Terrain))
            {
                reason = "Snow requires a mountain with local weather. Start the simulation to see it.";
                return false;
            }
            terrain = static_cast<u64>(scene.GetAllEntitiesWith<IDComponent>().get<IDComponent>(geo->Terrain).ID);
            const auto& grid = mountain->Grid;
            field = TerrainOverlayField::Empty(Snow::kResolution, Snow::kResolution);
            for (i32 i = 0, size = grid.Size(); i < size; ++i)
            {
                const auto& cell = grid[i];
                const auto band = kind == Kind::SnowDepth
                                      ? static_cast<u8>(std::lower_bound(kDepthUpperMm.begin(), kDepthUpperMm.end(), cell.Snow.DepthMm()) - kDepthUpperMm.begin())
                                      : static_cast<u8>(Snow::Classify(cell.Snow, mountain->Wear[i]));
                for (i32 z = cell.Z; z < cell.Z + cell.Width; ++z)
                    for (i32 x = cell.X; x < cell.X + cell.Width; ++x)
                        field.Classes[z * Snow::kResolution + x] = band;
            }
            return true;
        }

        bool DescribeSlope(const ContentDatabase& content, Description& out, u64 rating)
        {
            const auto grades = SlopeGrades(content, rating);
            out.Legend.Title = grades.IsEmpty() ? FString("Slope") : FString(std::format("Slope ({})", grades[0].Convention));
            f32 last = 0.0f;
            u32 band = 0;
            for (const Grade& grade : grades)
            {
                const auto bound = static_cast<f32>(grade.MaxGradient);
                if (!(bound > last))
                    continue;
                last = bound;
                out.Legend.Classes.Add({ FString(std::format("Up to {}: {} grade", Percent(grade.MaxGradient), grade.Name)), grade.Color,
                                         kSlopePatterns[band % kSlopePatterns.size()] });
                ++band;
            }
            out.Legend.Classes.Add({ FString(std::format("Over {}: steeper than any grade", Percent(last))), glm::vec3(0.55f, 0.1f, 0.75f),
                                     kInvalidPattern });
            out.Notes.Add(FString(std::format("Buildings need ground of {:g} degrees ({:.0f} %) or less.", Construction::kMaximumBuildableSlopeDegrees,
                                              100.0 * std::tan(Construction::kMaximumBuildableSlopeDegrees * 3.14159265358979 / 180.0))));
            out.Notes.Add("Gradients come from the construction terrain's height field, interpolated between its samples.");
            NoteSharedPatterns(out.Legend, out.Notes);
            return true;
        }

        void DescribeRuns(const Scene& scene, const ContentDatabase& content, Description& out)
        {
            const TArray<Grade> grades = Grades(content);
            out.Legend.Title = "Run difficulty";
            for (i32 i = 0; i < grades.Num(); ++i)
            {
                out.Legend.Classes.Add({ FString(std::format("{}: as advertised", grades[i].Name)), grades[i].Color,
                                         kGradePatterns[static_cast<sizet>(i) % kGradePatterns.size()] });
            }
            out.Legend.Classes.Add({ "Invalid: see the run's reasons", glm::vec3(1.0f, 0.15f, 0.55f), kInvalidPattern });
            out.Legend.Classes.Add({ "Advertised easier than it is", glm::vec3(1.0f, 0.55f, 0.0f), kEasierPattern });
            out.Legend.Classes.Add({ "Advertised harder than it is", glm::vec3(0.8f, 0.8f, 0.8f), kHarderPattern });

            const auto* network = PisteNetwork::Find(scene);
            if (OtherGradeClassNeeded(network, grades, content))
                out.Legend.Classes.Add({ "Advertised as another grade of the same rank", glm::vec3(0.35f, 0.75f, 1.0f), kOtherGradePattern });
            std::vector<std::string> unchecked;
            if (network)
            {
                for (const auto& [key, piste] : network->GetPistes())
                {
                    const RunAssessment run = Assess(*network, piste, grades, content);
                    if (run.WidthUnchecked)
                        unchecked.push_back(piste.Name.IsEmpty() ? std::format("Run {}", piste.Key) : std::string(std::string_view(piste.Name)));
                    out.Notes.Add(FString(DescribeRun(piste, run, grades)));
                }
            }
            if (out.Notes.IsEmpty())
                out.Notes.Add("No runs yet: a run shows here with its advertised and assessed grade.");
            // Per run: a rule with a minimum width checks it, one without does not.
            if (!unchecked.empty())
            {
                std::string names;
                for (const std::string& name : unchecked)
                    names += (names.empty() ? "" : ", ") + name;
                out.Notes.Add(FString(std::format("Width not checked for {}: its piste rule sets no minimum width.", names)));
            }
            NoteSharedPatterns(out.Legend, out.Notes);
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        MonoString* ToMono(std::string_view text)
        {
            return ScriptEngine::CreateString(std::string(text).c_str());
        }

        // A label or note goes on one tab-separated line: escape what would split it
        // (OverlayDescription.Unescape in C# reverses this).
        std::string Escape(std::string_view text)
        {
            std::string out;
            out.reserve(text.size());
            for (const char c : text)
            {
                switch (c)
                {
                    case '\\':
                        out += "\\\\";
                        break;
                    case '\t':
                        out += "\\t";
                        break;
                    case '\n':
                        out += "\\n";
                        break;
                    case '\r':
                        break;
                    default:
                        out += c;
                }
            }
            return out;
        }

        bool ValidKind(u32 kind)
        {
            return kind < static_cast<u32>(Kind::Count);
        }

        // One line per legend class: "<pattern index>\t<pattern name>\t<r> <g> <b>\t<label>",
        // then a line "--", then the notes. The title is the first line.
        MonoString* ScriptGetDescription(u32 kind, u64 rating)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !ValidKind(kind) || static_cast<Kind>(kind) == Kind::None)
                return nullptr;
            Description description;
            std::string reason;
            if (!Describe(*scene, static_cast<Kind>(kind), description, reason, rating))
                return ToMono("Unavailable\n--\n" + reason);
            std::string text = Escape(std::string_view(description.Legend.Title)) + '\n';
            for (const auto& entry : description.Legend.Classes)
                text += std::format("{}\t{}\t{:.3f} {:.3f} {:.3f}\t{}\n", static_cast<u32>(entry.Pattern), DescribePattern(entry.Pattern), entry.Color.r,
                                    entry.Color.g, entry.Color.b, Escape(std::string_view(entry.Label)));
            text += "--";
            for (const auto& note : description.Notes)
                text += '\n' + Escape(std::string_view(note));
            return ToMono(text);
        }

        // The field `kind` shows, its size and the terrain entity it covers; null when
        // built, the reason otherwise. The engine's TerrainOverlay draws it (C#).
        MonoString* ScriptGetField(u32 kind, u64 rating, MonoArray** classes, u32* width, u32* height, u64* terrain)
        {
            *classes = nullptr;
            *width = 0;
            *height = 0;
            *terrain = 0;
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return ToMono("There is no active scene.");
            if (!ValidKind(kind) || static_cast<Kind>(kind) == Kind::None)
                return ToMono("Unknown overlay.");
            TerrainOverlayField field;
            std::string reason;
            if (!BuildField(*scene, static_cast<Kind>(kind), field, *terrain, reason, rating))
                return ToMono(reason);
            MonoArray* array = ::mono_array_new(::mono_domain_get(), ::mono_get_byte_class(), static_cast<uintptr_t>(field.Classes.Num()));
            std::memcpy(::mono_array_addr_with_size(array, 1, 0), field.Classes.GetData(), static_cast<sizet>(field.Classes.Num()));
            *classes = array;
            *width = field.Width;
            *height = field.Height;
            return nullptr;
        }

        u64 ScriptRevision(u32 kind)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return scene && ValidKind(kind) ? Revision(*scene, static_cast<Kind>(kind)) : 0;
        }
#endif
    } // namespace

    bool Describe(const Scene& scene, Kind kind, Description& out, std::string& reason, u64 rating)
    {
        out = {};
        if (kind == Kind::None || kind >= Kind::Count)
        {
            reason = "No overlay.";
            return false;
        }
        if (kind == Kind::SnowDepth || kind == Kind::SnowQuality)
        {
            DescribeSnow(kind, out);
            return true;
        }
        const auto content = Content::ForScene(scene, &reason);
        if (!content)
            return false;
        if (kind == Kind::Slope)
            return DescribeSlope(*content, out, rating);
        DescribeRuns(scene, *content, out);
        return true;
    }

    bool BuildField(const Scene& scene, Kind kind, TerrainOverlayField& field, u64& terrain, std::string& reason, u64 rating)
    {
        switch (kind)
        {
            case Kind::Slope:
                return SlopeField(scene, field, terrain, reason, rating);
            case Kind::RunDifficulty:
                return RunField(scene, field, terrain, reason);
            case Kind::SnowDepth:
            case Kind::SnowQuality:
                return SnowField(scene, kind, field, terrain, reason);
            case Kind::None:
            case Kind::Count:
                break;
        }
        reason = "No overlay.";
        return false;
    }

    GradeComparison CompareGrades(std::string_view advertised, i64 advertisedRank, std::string_view assessed, i64 assessedRank)
    {
        if (advertisedRank < assessedRank)
            return GradeComparison::AdvertisedEasier;
        if (advertisedRank > assessedRank)
            return GradeComparison::AdvertisedHarder;
        return advertised == assessed ? GradeComparison::Same : GradeComparison::AdvertisedOtherGradeOfTheSameRank;
    }

    u64 Revision(const Scene& scene, Kind kind)
    {
        CanonicalHasher hash;
        hash.WriteU32(static_cast<u32>(kind));
        if (kind == Kind::SnowDepth || kind == Kind::SnowQuality)
        {
            if (const auto* mountain = Snow::Find(scene))
                hash.WriteU64(mountain->Revision);
            if (const auto geo = GeoReference::Find(scene))
            {
                hash.WriteU64(static_cast<u64>(scene.GetAllEntitiesWith<IDComponent>().get<IDComponent>(geo->Terrain).ID));
                // Removing the terrain in paused Play invalidates SnowField
                // without advancing the snow hour or changing the entity ID.
                hash.WriteBool(scene.GetAllEntitiesWith<TerrainComponent>().contains(geo->Terrain));
            }
            return hash.Finish();
        }
        if (const auto content = Content::ForScene(scene))
            hash.WriteU64(content->GetFingerprint().Value);
        if (const auto* site = Construction::Find(scene))
        {
            // Which terrain: another one with the same geometry still needs the overlay moved.
            hash.WriteU64(site->Parcel);
            hash.WriteU64(site->TerrainFingerprint.value_or(0));
            // The height field the slope is read from, and the live dimensions that
            // scale it (an inspector edit during Play changes those, not the samples).
            hash.WriteU64(Construction::ReadHeightFingerprint(scene, *site));
            if (const auto terrain = scene.TryGetEntityWithUUID(UUID(site->Parcel)); terrain && terrain->HasComponent<TerrainComponent>())
            {
                const auto& surface = terrain->GetComponent<TerrainComponent>();
                hash.WriteF32(surface.m_WorldSizeX);
                hash.WriteF32(surface.m_WorldSizeZ);
                hash.WriteF32(surface.m_HeightScale);
                // Its rotation and scale change world slopes; a translation (a rebase) does not.
                const glm::mat4 world = scene.GetWorldTransform(static_cast<entt::entity>(*terrain));
                const glm::mat3 basis(world);
                for (i32 column = 0; column < 3; ++column)
                    for (i32 row = 0; row < 3; ++row)
                        hash.WriteF32(basis[column][row]);
                // Runs are stored in absolute centimetres, so moving the terrain moves them
                // across its field; a rebase leaves its absolute position where it was.
                if (kind == Kind::RunDifficulty)
                {
                    // Whole centimetres: the f32 sum can differ in its last bit after a
                    // rebase, which must not count as a move.
                    const glm::vec3 absolute = scene.RebasedToAbsolute(glm::vec3(world[3]));
                    hash.WriteI64(static_cast<i64>(std::llround(static_cast<f64>(absolute.x) * 100.0)));
                    hash.WriteI64(static_cast<i64>(std::llround(static_cast<f64>(absolute.y) * 100.0)));
                    hash.WriteI64(static_cast<i64>(std::llround(static_cast<f64>(absolute.z) * 100.0)));
                }
            }
        }
        if (kind == Kind::RunDifficulty)
        {
            if (const auto* network = PisteNetwork::Find(scene))
                network->Digest(hash);
        }
        return hash.Finish();
    }

    void Register([[maybe_unused]] GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Overlay_GetDescription", reinterpret_cast<const void*>(&ScriptGetDescription));
        registry.AddScriptBinding("Kestrel.InternalCalls::Overlay_GetField", reinterpret_cast<const void*>(&ScriptGetField));
        registry.AddScriptBinding("Kestrel.InternalCalls::Overlay_GetRevision", reinterpret_cast<const void*>(&ScriptRevision));
#endif
    }
} // namespace Kestrel::Overlays
