#include "OloEnginePCH.h"

#include "Kestrel/Presentation/KestrelOverlays.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <string_view>

namespace Kestrel::Overlays
{
    using namespace OloEngine;

    namespace
    {
        // Run-difficulty fields are painted at this many cells across the parcel:
        // about 10 m per cell on the slice's 10 km terrain, two or more across a run.
        constexpr u32 kRunFieldCells = 1024;
        constexpr u32 kBakeResolution = 2048;
        // Issues listed per run in the notes; the rest are counted.
        constexpr i32 kIssuesPerRun = 3;

        // The grade patterns, by rank order. The status classes below take the
        // remaining patterns, so a run's state never depends on colour alone.
        constexpr std::array kGradePatterns{ TerrainOverlayPattern::Solid, TerrainOverlayPattern::Diagonal,
                                             TerrainOverlayPattern::AntiDiagonal, TerrainOverlayPattern::Vertical };
        constexpr auto kInvalidPattern = TerrainOverlayPattern::Dots;
        constexpr auto kEasierPattern = TerrainOverlayPattern::CrossHatch;
        constexpr auto kHarderPattern = TerrainOverlayPattern::Horizontal;

        struct Grade
        {
            std::string_view Id;
            std::string_view Name;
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
                grade.Name = rule->GetString("Name").value_or(grade.Id);
                grade.Rank = rule->GetInteger("Rank").value_or(0);
                grade.MaxGradient = rule->GetNumber("MaxGradientPercent").value_or(0.0);
                if (const auto color = rule->GetVec4("Color"))
                    grade.Color = glm::clamp(glm::vec3(*color), glm::vec3(0.0f), glm::vec3(1.0f));
                grades.Add(grade);
            }
            std::sort(grades.begin(), grades.end(), [](const Grade& a, const Grade& b)
                      { return a.Rank != b.Rank ? a.Rank < b.Rank : (a.MaxGradient != b.MaxGradient ? a.MaxGradient < b.MaxGradient : a.Id < b.Id); });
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
            AdvertisedEasier,
            Invalid
        };

        struct RunClasses
        {
            u8 Invalid = 0;
            u8 Easier = 0;
            u8 Harder = 0;
        };

        RunClasses StatusClasses(const TArray<Grade>& grades)
        {
            const auto first = static_cast<u8>(grades.Num());
            return { first, static_cast<u8>(first + 1), static_cast<u8>(first + 2) };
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
            // The rules carry no minimum width yet (EXP-05): a zero width is the
            // network's "width not checked", reported once, not a broken run.
            for (const auto& issue : network.ValidatePiste(piste.Key, 0, content))
            {
                if (issue.Reason == PisteNetwork::GeometryReason::InvalidMinimumWidth)
                    result.WidthUnchecked = true;
                else
                    result.Issues.Add(issue);
            }
            const i32 advertised = FindGrade(grades, std::string_view(piste.Advertised));
            if (!result.Issues.IsEmpty() || result.Assessed < 0 || advertised < 0)
                result.State = RunState::Invalid;
            else if (grades[advertised].Rank < grades[result.Assessed].Rank)
                result.State = RunState::AdvertisedEasier;
            else if (grades[advertised].Rank > grades[result.Assessed].Rank)
                result.State = RunState::AdvertisedHarder;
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
                case RunState::AsAdvertised:
                    break;
            }
            return static_cast<u8>(run.Assessed);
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
                case RunState::Invalid:
                    line += ". Invalid:";
                    if (run.Issues.IsEmpty())
                        line += " its assessed or advertised grade is not a known piste rule.";
                    for (i32 i = 0; i < std::min(run.Issues.Num(), kIssuesPerRun); ++i)
                    {
                        const auto& issue = run.Issues[i];
                        line += std::format(" {} (segment {}, sample {}).", PisteNetwork::Describe(issue.Reason), issue.Segment, issue.SampleIndex);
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
            if (!Math::IsFinite(inverse) || !(terrain.m_WorldSizeX > 0.0f) || !(terrain.m_WorldSizeZ > 0.0f))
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
            field = TerrainOverlayField::Empty(kRunFieldCells, kRunFieldCells);
            const auto* network = PisteNetwork::Find(scene);
            if (!network)
                return true;

            const TArray<Grade> grades = Grades(*content);
            const RunClasses status = StatusClasses(grades);
            // Paint the least severe first, so a problem on a shared segment shows.
            TArray<std::pair<u8, const PisteNetwork::NamedPiste*>> runs;
            for (const auto& [key, piste] : network->GetPistes())
            {
                const RunAssessment run = Assess(*network, piste, grades, *content);
                runs.Add({ static_cast<u8>(run.State), &piste });
            }
            std::stable_sort(runs.begin(), runs.end(), [](const auto& a, const auto& b)
                             { return a.first < b.first; });

            const glm::vec2 cellsPerMetre = glm::vec2(static_cast<f32>(kRunFieldCells)) / parcel.Extent;
            const auto toCell = [&](const PisteNetwork::Sample& sample)
            {
                const glm::vec4 world(static_cast<f32>(sample.Position.X) * 0.01f, 0.0f, static_cast<f32>(sample.Position.Z) * 0.01f, 1.0f);
                const glm::vec4 local = parcel.WorldToLocal * world;
                return glm::vec2(local.x, local.z) * cellsPerMetre;
            };
            const f32 cellsPerWidthCm = 0.005f * std::min(cellsPerMetre.x, cellsPerMetre.y); // half width, metres to cells
            for (const auto& [state, piste] : runs)
            {
                const u8 classIndex = ClassOf(Assess(*network, *piste, grades, *content), status);
                for (const PisteNetwork::Id segment : piste->Segments)
                {
                    const auto corridor = network->GetCorridors().find(segment);
                    if (corridor == network->GetCorridors().end())
                        continue;
                    const auto& samples = corridor->second.Samples;
                    for (i32 i = 0; i + 1 < samples.Num(); ++i)
                    {
                        PaintStrip(field, toCell(samples[i]), toCell(samples[i + 1]), static_cast<f32>(samples[i].Width) * cellsPerWidthCm,
                                   static_cast<f32>(samples[i + 1].Width) * cellsPerWidthCm, classIndex);
                    }
                }
            }
            return true;
        }

        bool SlopeField(const Scene& scene, TerrainOverlayField& field, u64& terrainId, std::string& reason)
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
            for (const Grade& grade : Grades(*content))
            {
                const auto bound = static_cast<f32>(grade.MaxGradient);
                if (bound > 0.0f && (bounds.IsEmpty() || bound > bounds.Last()))
                    bounds.Add(bound);
            }
            field = ClassifyScalarField(cells, cells, { gradients.GetData(), static_cast<sizet>(gradients.Num()) },
                                        { bounds.GetData(), static_cast<sizet>(bounds.Num()) });
            if (!field.IsValid())
            {
                reason = "The piste rules' gradients do not form ascending bands.";
                return false;
            }
            terrainId = site->Parcel;
            return true;
        }

        bool DescribeSlope(const ContentDatabase& content, Description& out)
        {
            out.Legend.Title = "Slope";
            f32 last = 0.0f;
            u32 band = 0;
            for (const Grade& grade : Grades(content))
            {
                const auto bound = static_cast<f32>(grade.MaxGradient);
                if (!(bound > last))
                    continue;
                last = bound;
                out.Legend.Classes.Add({ FString(std::format("Up to {}: {} grade", Percent(grade.MaxGradient), grade.Name)), grade.Color,
                                         kGradePatterns[band % kGradePatterns.size()] });
                ++band;
            }
            out.Legend.Classes.Add({ FString(std::format("Over {}: steeper than any grade", Percent(last))), glm::vec3(0.55f, 0.1f, 0.75f),
                                     kInvalidPattern });
            out.Notes.Add(FString(std::format("Buildings need ground of {:g} degrees ({:.0f} %) or less.", Construction::kMaximumBuildableSlopeDegrees,
                                              100.0 * std::tan(Construction::kMaximumBuildableSlopeDegrees * 3.14159265358979 / 180.0))));
            out.Notes.Add("Gradients come from the construction terrain, cell by cell.");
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
            bool widthUnchecked = false;
            if (network)
            {
                for (const auto& [key, piste] : network->GetPistes())
                {
                    const RunAssessment run = Assess(*network, piste, grades, content);
                    widthUnchecked = widthUnchecked || run.WidthUnchecked;
                    out.Notes.Add(FString(DescribeRun(piste, run, grades)));
                }
            }
            if (out.Notes.IsEmpty())
                out.Notes.Add("No runs yet: a run shows here with its advertised and assessed grade.");
            if (widthUnchecked)
                out.Notes.Add("Width not checked: the piste rules set no minimum width yet.");
        }

        TerrainOverlayBakeSettings BakeSettings()
        {
            TerrainOverlayBakeSettings settings;
            settings.Resolution = kBakeResolution;
            return settings;
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        MonoString* ToMono(std::string_view text)
        {
            return ScriptEngine::CreateString(std::string(text).c_str());
        }

        bool ValidKind(u32 kind)
        {
            return kind < static_cast<u32>(Kind::Count);
        }

        MonoString* ScriptShow(u32 kind)
        {
            Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene)
                return ToMono("There is no active scene.");
            if (!ValidKind(kind))
                return ToMono("Unknown overlay.");
            std::string reason;
            return Show(*scene, static_cast<Kind>(kind), reason) ? nullptr : ToMono(reason);
        }

        // One line per legend class: "<pattern>\t<r> <g> <b>\t<label>", then a line
        // "--", then the notes. The title is the first line.
        MonoString* ScriptDescribe(u32 kind)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            if (!scene || !ValidKind(kind) || static_cast<Kind>(kind) == Kind::None)
                return nullptr;
            Description description;
            std::string reason;
            if (!Describe(*scene, static_cast<Kind>(kind), description, reason))
                return ToMono("Unavailable\n--\n" + reason);
            std::string text = std::string(std::string_view(description.Legend.Title)) + '\n';
            for (const auto& entry : description.Legend.Classes)
                text += std::format("{}\t{:.3f} {:.3f} {:.3f}\t{}\n", DescribePattern(entry.Pattern), entry.Color.r, entry.Color.g, entry.Color.b,
                                    std::string_view(entry.Label));
            text += "--";
            for (const auto& note : description.Notes)
                text += '\n' + std::string(std::string_view(note));
            return ToMono(text);
        }

        u64 ScriptRevision(u32 kind)
        {
            const Scene* scene = ScriptEngine::GetSceneContext();
            return scene && ValidKind(kind) ? Revision(*scene, static_cast<Kind>(kind)) : 0;
        }
#endif
    } // namespace

    bool Describe(const Scene& scene, Kind kind, Description& out, std::string& reason)
    {
        out = {};
        if (kind == Kind::None || kind >= Kind::Count)
        {
            reason = "No overlay.";
            return false;
        }
        const auto content = Content::ForScene(scene, &reason);
        if (!content)
            return false;
        if (kind == Kind::Slope)
            return DescribeSlope(*content, out);
        DescribeRuns(scene, *content, out);
        return true;
    }

    bool BuildField(const Scene& scene, Kind kind, TerrainOverlayField& field, u64& terrain, std::string& reason)
    {
        switch (kind)
        {
            case Kind::Slope:
                return SlopeField(scene, field, terrain, reason);
            case Kind::RunDifficulty:
                return RunField(scene, field, terrain, reason);
            case Kind::None:
            case Kind::Count:
                break;
        }
        reason = "No overlay.";
        return false;
    }

    u64 Revision(const Scene& scene, Kind kind)
    {
        CanonicalHasher hash;
        hash.WriteU32(static_cast<u32>(kind));
        if (const auto content = Content::ForScene(scene))
            hash.WriteU64(content->GetFingerprint().Value);
        if (const auto* site = Construction::Find(scene))
            hash.WriteU64(site->TerrainFingerprint.value_or(0));
        if (kind == Kind::RunDifficulty)
        {
            if (const auto* network = PisteNetwork::Find(scene))
                network->Digest(hash);
        }
        return hash.Finish();
    }

    bool Show(Scene& scene, Kind kind, std::string& reason)
    {
        if (kind == Kind::None)
        {
            for (const auto entity : scene.GetAllEntitiesWith<TerrainComponent>())
                HideTerrainOverlay(scene, Entity{ entity, &scene });
            return true;
        }
        Description description;
        TerrainOverlayField field;
        u64 terrainId = 0;
        if (!Describe(scene, kind, description, reason) || !BuildField(scene, kind, field, terrainId, reason))
            return false;
        const auto terrain = scene.TryGetEntityWithUUID(UUID(terrainId));
        if (!terrain)
        {
            reason = "The parcel terrain is gone.";
            return false;
        }
        const TerrainOverlayImage image = BakeTerrainOverlay(field, description.Legend, BakeSettings());
        if (!ShowTerrainOverlay(scene, *terrain, image))
        {
            reason = "The overlay could not be drawn (see the log).";
            return false;
        }
        return true;
    }

    void Register([[maybe_unused]] GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Overlay_Show", reinterpret_cast<const void*>(&ScriptShow));
        registry.AddScriptBinding("Kestrel.InternalCalls::Overlay_Describe", reinterpret_cast<const void*>(&ScriptDescribe));
        registry.AddScriptBinding("Kestrel.InternalCalls::Overlay_GetRevision", reinterpret_cast<const void*>(&ScriptRevision));
#endif
    }
} // namespace Kestrel::Overlays
